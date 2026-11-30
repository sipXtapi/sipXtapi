//  
// Copyright (C) 2007-2026 SIPez LLC. All rights reserved.
//
// Copyright (C) 2007-2008 SIPfoundry Inc.
// Licensed by SIPfoundry under the LGPL license.
//
// $$
///////////////////////////////////////////////////////////////////////////////

// Author: Alexander Chemeris <Alexander DOT Chemeris AT SIPez DOT com>

// SYSTEM INCLUDES
#include <assert.h>

// APPLICATION INCLUDES
#include <os/OsWriteLock.h>
#include <os/OsReadLock.h>
#include <os/OsDateTime.h>
#include <os/OsSysLog.h>
#include <os/OsTask.h>
#include <os/OsMsgDispatcher.h>
#include <utl/UtlInt.h>
#include <utl/UtlSList.h>
#include <utl/UtlVoidPtr.h>
#include <utl/UtlDList.h>
#include <utl/UtlDListIterator.h>
#include <utl/UtlHashBagIterator.h>
#include <utl/UtlRscTrace.h>
#include <mp/MpOutputDeviceManager.h>
#include <mp/MpOutputDeviceDriver.h>
#include <mp/MpAudioOutputConnection.h>
#include <mp/MpBuf.h>
#include <mp/MpAudioBuf.h>
#include <mp/MpResNotificationMsg.h>


// EXTERNAL FUNCTIONS
// EXTERNAL VARIABLES
// CONSTANTS
// STATIC VARIABLE INITIALIZATIONS
// Drivers whose disable took the fire-escape path are parked here for
// the life of the process instead of being deleted: a stuck callback
// thread may still reference them. Never drained. See
// MpodWinMM::disableDevice and lastDisableEscaped().
// Allocated on first use and never freed: it holds objects we leak on
// purpose, and a file-scope container would be destroyed at DLL detach
// after the static lock its destructor needs, crashing process exit.
static UtlSList* spRetiredDrivers = NULL;
// PRIVATE CLASSES

/* //////////////////////////// PUBLIC //////////////////////////////////// */

/* ============================ CREATORS ================================== */

// Constructor
MpOutputDeviceManager::MpOutputDeviceManager(unsigned defaultSamplesPerFrame, 
                                             unsigned defaultSamplesPerSecond,
                                             MpFrameTime defaultMixerBufferLength)
: mRwMutex(OsRWMutex::Q_PRIORITY)
, mLastDeviceId(0)
, mDefaultSamplesPerFrame(defaultSamplesPerFrame)
, mDefaultSamplesPerSecond(defaultSamplesPerSecond)
, mDefaultBufferLength(defaultMixerBufferLength)
, mCurrentTickerDevice(MP_INVALID_OUTPUT_DEVICE_HANDLE)
{
   assert(mDefaultSamplesPerFrame > 0);
   assert(mDefaultSamplesPerSecond > 0);
   assert(mDefaultBufferLength > 0);

   OsDateTime::getCurTime(mTimeZero);
}


// Destructor
MpOutputDeviceManager::~MpOutputDeviceManager()
{
   // All devices (and connections, so) should be removed from manager before
   // manager destroyed.
   assert(mConnectionsByDeviceName.entries() == 0);
   assert(mConnectionsByDeviceId.entries() == 0);

   // remove and delete all UtlVoidPtr remaining.  The dispatchers they point to do not need
   // to be freed.
   mNotifiers.destroyAll();
}

/* ============================ MANIPULATORS ============================== */
int MpOutputDeviceManager::addDevice(MpOutputDeviceDriver *newDevice)
{
   OsWriteLock lock(mRwMutex);

   // Be sure device ID will not wrap over MAX_INT.
   assert(mLastDeviceId < mLastDeviceId+1);
   // Get new device ID.
   MpOutputDeviceHandle newDeviceId = ++mLastDeviceId;

   // Create a connection to contain the device and its buffered frames
   MpAudioOutputConnection* connection = 
      new MpAudioOutputConnection(newDeviceId, newDevice);

   // Map by device name string
   UtlInt* idValue = new UtlInt(newDeviceId);
   OsSysLog::add(FAC_MP, PRI_DEBUG,
                 "MpOutputDeviceManager::addDevice dev: %s id: %d", 
                 newDevice->data(), newDeviceId);
   mConnectionsByDeviceName.insertKeyAndValue(newDevice, idValue);

   // Map by device ID
   mConnectionsByDeviceId.insert(connection);

   return newDeviceId;
}


MpOutputDeviceDriver* MpOutputDeviceManager::removeDevice(MpOutputDeviceHandle deviceId)
{
   MpAudioOutputConnection* connection = NULL;
   MpOutputDeviceDriver* deviceDriver = NULL;

   OsWriteLock lock(mRwMutex);

   connection = findConnectionBlocking(deviceId);

   if (connection != NULL && connection->getUseCount() == 0)
   {
      // Remove from the id indexed container
      mConnectionsByDeviceId.remove(connection);

      deviceDriver = connection->getDeviceDriver();
      assert(deviceDriver != NULL);

      // Get the int value mapped in the hash so we can clean up
      UtlInt* deviceIdInt =
         (UtlInt*) mConnectionsByDeviceName.findValue(deviceDriver);

      // Remove from the name indexed hash
      mConnectionsByDeviceName.remove(deviceDriver);
      if (deviceIdInt)
      {
         OsSysLog::add(FAC_MP, PRI_DEBUG,
                       "MpOutputDeviceManager::removeDevice dev: %s id: %d", 
                       deviceDriver->data(), deviceIdInt->getValue());
         delete deviceIdInt;
         deviceIdInt = NULL;
      }

      if (deviceDriver->lastDisableEscaped())
      {
         // A push stuck in the escaped driver may still return into
         // readyForDataCallback, which uses this connection.
         char what[256];
         snprintf(what, sizeof(what), "output connection for '%s'",
                  deviceDriver->getDeviceName().data());
         UtlRscCount::quarantine(what, 1, (long)sizeof(MpAudioOutputConnection),
            "removeDevice: its driver's disable escaped; a stuck push may "
            "still use it",
            false);
      }
      else
      {
         delete connection;
      }
      connection = NULL;
   }

   // deviceDriver of NULL is returned if:
   //    * The connection is not found.
   //    * The connection is found, but the connection was already in use.
   return deviceDriver;
}


int MpOutputDeviceManager::removeAllDevices()
{
    int numRemoved = 0;
    MpOutputDeviceHandle deviceId = MP_INVALID_OUTPUT_DEVICE_HANDLE;

    while(mConnectionsByDeviceId.entries())
    {
        {
            OsWriteLock lock(mRwMutex);
            MpAudioOutputConnection* connection = NULL;
            UtlHashBagIterator iterator(mConnectionsByDeviceId);
            if((connection = (MpAudioOutputConnection*) iterator()))
            {
                deviceId = connection->getValue();
            }
            else
            {
                deviceId = MP_INVALID_OUTPUT_DEVICE_HANDLE;
            }
        }

        if(deviceId > MP_INVALID_OUTPUT_DEVICE_HANDLE)
        {
            // If device is not disabled, disable it
            if(isDeviceEnabled(deviceId))
            {
                disableDevice(deviceId);
            }

            // Remove device
            MpOutputDeviceDriver* deviceDriver = removeDevice(deviceId);

            // Need to delete the device as it is not in removeDevice.
            // Exception: a driver whose last disable took the fire-
            // escape path has a callback thread that may still be inside
            // a wave call referencing the object. It must never be
            // freed; park it on a process-lifetime retire list instead
            // (intentional leak, one object per misbehaving-driver
            // incident).
            if(deviceDriver)
            {
                if (deviceDriver->lastDisableEscaped())
                {
                    // Nothing it registered may call back into this
                    // manager once the manager is gone.
                    deviceDriver->prepareForRetire();

                    char what[256];
                    snprintf(what, sizeof(what),
                             "output driver '%s' (retired)",
                             deviceDriver->getDeviceName().data());
                    UtlRscCount::quarantine(what, 1, 0,
                        "removeAllDevices: its disable escaped teardown and "
                        "a stuck thread may still reference it; object size "
                        "not known here",
                        true);

                    if (spRetiredDrivers == NULL)
                    {
                        spRetiredDrivers = new UtlSList();
                    }
                    spRetiredDrivers->append(deviceDriver);
                }
                else
                {
                    delete deviceDriver;
                }
                deviceDriver = NULL;
            }

            numRemoved++;
        }
    }

    return(numRemoved);
}

OsStatus MpOutputDeviceManager::enableDevice(MpOutputDeviceHandle deviceId,
                                             MpFrameTime mixerBufferLength,
                                             uint32_t samplesPerFrame,
                                             uint32_t samplesPerSec)
{
   OsStatus status = OS_NOT_FOUND;
   MpAudioOutputConnection* connection = NULL;
   UtlInt deviceKey(deviceId);

   OsWriteLock lock(mRwMutex);

   // If mixer buffer length or sample rate or samples per frame
   // were not provided, use defaults.
   mixerBufferLength = (mixerBufferLength == 0) ? mDefaultBufferLength : mixerBufferLength;
   samplesPerFrame = (samplesPerFrame == 0) ? mDefaultSamplesPerFrame : samplesPerFrame;
   samplesPerSec = (samplesPerSec == 0) ? mDefaultSamplesPerSecond : samplesPerSec;

   connection = (MpAudioOutputConnection*) mConnectionsByDeviceId.find(&deviceKey);

   if (connection != NULL)
   {
       status = connection->enableDevice(samplesPerFrame, 
                                         samplesPerSec,
                                         0,
                                         mixerBufferLength);
       OsSysLog::add(FAC_MP, PRI_DEBUG,
           "MpOutputDeviceManager::enableDevice enableDevice(samplesPerFrames: %d, samplesPerSec: %d,0, mixerBufferLength: %d) id: %d (%s) returned: %d",
           samplesPerFrame, samplesPerSec, mixerBufferLength, deviceId, (connection->getDeviceDriver()->getDeviceName()).data(), status);
   }
   else
   {
       OsSysLog::add(FAC_MP, PRI_ERR, "MpOutputDeviceManager::enableDevice deviceId: %d, connection not found",
           deviceId);
   }

   return(status);
}


OsStatus MpOutputDeviceManager::disableDevice(MpOutputDeviceHandle deviceId)
{
   OsStatus status = OS_NOT_FOUND;
   MpAudioOutputConnection* connection = NULL;
   UtlInt deviceKey(deviceId);

   {
      // Lock is taken to increase use count only.
      OsWriteLock lock(mRwMutex);

      connection = findConnectionBlocking(deviceId);

      if (connection != NULL)
      {
         if (connection->getUseCount() > 0)
         {
            // If the connection is in use by someone else,
            // then we indicate that the connection is busy.
            status = OS_BUSY;
         }
         else
         {
            // It's ok to disable now,
            // Set the connection in use.
            status = OS_SUCCESS;
            connection->increaseUseCount();
         }
      }
   }

   UtlString deviceName;

   if (status == OS_SUCCESS)
   {
      status = 
         connection->disableDevice();

      deviceName = connection->getDeviceDriver()->getDeviceName();

      {
         // Lock is took to decrease use count only.
         OsWriteLock lock(mRwMutex);
         connection->decreaseUseCount();
      }
   }

   OsSysLog::add(FAC_MP, PRI_DEBUG,
       "MpOutputDeviceManager::disableDevice(%d) (%s) return: %d",
       deviceId, deviceName.data(), status);

   return status;
}


OsStatus MpOutputDeviceManager::disableAllDevicesExcept(int exceptCount, MpOutputDeviceHandle exceptDeviceIds[])
{
    OsSysLog::add(FAC_MP, PRI_DEBUG,
        "MpOutputDeviceManager::disableAllDevicesExcept(%d, %p)", exceptCount, exceptDeviceIds);
    OsStatus status = OS_SUCCESS;
    UtlDList exceptions;
    for(int i = 0; i < exceptCount; i++)
    {
        exceptions.append(new UtlInt(exceptDeviceIds[i]));
    }

    UtlDList disableList;

    // Lock is taken to get device IDs only.
    {
        OsWriteLock lock(mRwMutex);
        MpAudioOutputConnection* connection = NULL;
        UtlHashBagIterator iterator(mConnectionsByDeviceId);
        while((connection = (MpAudioOutputConnection*) iterator()))
        {
            // If not in the exception list, add to the list to be disabled
            UtlInt deviceIdInt(connection->getValue());
            if(exceptions.find(&deviceIdInt) == NULL)
            {
                disableList.append(new UtlInt(connection->getValue()));
            }
        }
    }

    // Disable the devices
    UtlDListIterator disableIterator(disableList);
    UtlInt* deviceIdPtr = NULL;
    while((deviceIdPtr = (UtlInt*) disableIterator()))
    {
        // Locking is done in disableDevice
        status = disableDevice(deviceIdPtr->getValue());
    }

    disableList.destroyAll();
    exceptions.destroyAll();

    return(status);
}

OsStatus MpOutputDeviceManager::pushFrameFirst(MpOutputDeviceHandle deviceId,
                                               MpFrameTime &frameTime,
                                               const MpBufPtr& frame,
                                               UtlBoolean initFrameTime)
{
   OsStatus status = OS_NOT_FOUND;
   MpAudioOutputConnection* connection = NULL;
   UtlInt deviceKey(deviceId);

   OsReadLock lock(mRwMutex);

   connection = (MpAudioOutputConnection*) mConnectionsByDeviceId.find(&deviceKey);

   if (connection != NULL)
   {
      if (frame.isValid())
      {
         // Send actual data to output device.
         MpAudioBufPtr pAudioFrame(const_cast<MpBufPtr&>(frame));

         if (!initFrameTime)
         {
            status = 
               connection->pushFrame(pAudioFrame->getSamplesNumber(),
                                     pAudioFrame->getSamplesPtr(),
                                     frameTime);
         }
         else
         {
            status = 
               connection->pushFrameBeginning(pAudioFrame->getSamplesNumber(),
                                              pAudioFrame->getSamplesPtr(),
                                              frameTime);
         }
      } 
      else
      {
         // Notify output device that no data will be sent during this
         // processing interval.
         if (!initFrameTime)
         {
            status = 
               connection->pushFrame(connection->getSamplesPerFrame(),
                                     NULL,
                                     frameTime);
         }
         else
         {
            status = 
               connection->pushFrameBeginning(connection->getSamplesPerFrame(),
                                              NULL,
                                              frameTime);
         }
      }
   }

   return status;
}

OsStatus MpOutputDeviceManager::pushFrame(MpOutputDeviceHandle deviceId,
                                          MpFrameTime frameTime,
                                          const MpBufPtr& frame)
{
   return pushFrameFirst(deviceId, frameTime, frame, FALSE);
}

OsStatus MpOutputDeviceManager::setFlowgraphTickerSource(MpOutputDeviceHandle deviceId,
                                                         OsNotification *pFlowgraphTicker)
{
    OsSysLog::add(FAC_MP, PRI_DEBUG,
        "MpOutputDeviceManager::setFlowgraphTickerSource(deviceId: %d, pFlowgraphTicker: %p)",
        deviceId, pFlowgraphTicker);
   OsStatus status = OS_SUCCESS;
   MpAudioOutputConnection* connection = NULL;
   OsWriteLock lock(mRwMutex);

   if (mCurrentTickerDevice != deviceId)
   {
      // Stop current ticker if was enabled.
      if (mCurrentTickerDevice != MP_INVALID_OUTPUT_DEVICE_HANDLE)
      {
         UtlInt deviceKey(mCurrentTickerDevice);
         connection = (MpAudioOutputConnection*) mConnectionsByDeviceId.find(&deviceKey);

         if (connection != NULL)
         {
            status = connection->disableFlowgraphTicker();
            OsSysLog::add(FAC_MP, PRI_ERR,
                "MpOutputDeviceManager::setFlowgraphTickerSource disableFlowgraphTicker currrent deviceId: %d returned: %d",
                mCurrentTickerDevice, status);
         }
         else
         {
             OsSysLog::add(FAC_MP, PRI_ERR,
                 "MpOutputDeviceManager::setFlowgraphTickerSource current deviceId: %d not found",
                 mCurrentTickerDevice);

            status = OS_INVALID_STATE;
         }

         mCurrentTickerDevice = MP_INVALID_OUTPUT_DEVICE_HANDLE;
      }

      // Start new ticker if requested.
      if (status == OS_SUCCESS && deviceId != MP_INVALID_OUTPUT_DEVICE_HANDLE)
      {
         UtlInt deviceKey(deviceId);
         connection = (MpAudioOutputConnection*) mConnectionsByDeviceId.find(&deviceKey);

         if (connection != NULL)
         {
            status = connection->enableFlowgraphTicker(pFlowgraphTicker);
            if (status == OS_SUCCESS)
            {
               mCurrentTickerDevice = deviceId;
            }
            OsSysLog::add(FAC_MP, PRI_DEBUG,
                "MpOutputDeviceManager::setFlowgraphTickerSource enableFlowgraphTicker deviceId: %d returned: %d",
                deviceId, status);
         }
         else
         {
             OsSysLog::add(FAC_MP, PRI_ERR,
                 "MpOutputDeviceManager::setFlowgraphTickerSource new deviceId: %d not found",
                 deviceId);
            status = OS_NOT_FOUND;
         }
      }

   }

   return status;
}

/* ============================ ACCESSORS ================================= */

OsStatus MpOutputDeviceManager::getDeviceName(MpOutputDeviceHandle deviceId,
                                              UtlString& deviceName) const
{
   OsStatus status = OS_NOT_FOUND;
   MpAudioOutputConnection* connection = NULL;
   UtlInt deviceKey(deviceId);
   MpOutputDeviceDriver* deviceDriver = NULL;

   OsReadLock lock(mRwMutex);

   connection =
      (MpAudioOutputConnection*) mConnectionsByDeviceId.find(&deviceKey);

   if (connection)
   {
      deviceDriver = connection->getDeviceDriver();
      assert(deviceDriver != NULL);
      if (deviceDriver != NULL)
      {
         status = OS_SUCCESS;
         deviceName = *deviceDriver;
      }
   }

   return status;
}


OsStatus MpOutputDeviceManager::getDeviceId(const UtlString& deviceName,
                                            MpOutputDeviceHandle &deviceId) const
{
   UtlString deviceString(deviceName);

   OsReadLock lock(mRwMutex);

   UtlInt* deviceKey = (UtlInt*) mConnectionsByDeviceName.findValue(&deviceString);

   if (deviceKey != NULL)
   {
      deviceId = deviceKey->getValue();
      return OS_SUCCESS;
   }
   else
   {
      deviceId = MP_INVALID_OUTPUT_DEVICE_HANDLE;
      return OS_NOT_FOUND;
   }
}


OsStatus MpOutputDeviceManager::getMixerBufferLength(MpOutputDeviceHandle deviceId,
                                                     MpFrameTime &length) const
{
   OsStatus status = OS_FAILED;
   MpAudioOutputConnection* connection = NULL;
   UtlInt deviceKey(deviceId);

   OsReadLock lock(mRwMutex);

   connection =
      (MpAudioOutputConnection*) mConnectionsByDeviceId.find(&deviceKey);

   if (connection)
   {
      length = connection->getMixerBufferLength();
      status = OS_SUCCESS;
   }
   else
   {
      length = 0;
      status = OS_NOT_FOUND;
   }

   return status;
}

MpFrameTime MpOutputDeviceManager::getCurrentFrameTime(MpOutputDeviceHandle deviceId) const
{
   MpFrameTime curFrameTime = 0;

   OsReadLock lock(mRwMutex);

   MpAudioOutputConnection* connectionFound = NULL;
   UtlInt deviceKey(deviceId);
   connectionFound =
      (MpAudioOutputConnection*) mConnectionsByDeviceId.find(&deviceKey);

   if (connectionFound)
   {
      curFrameTime = connectionFound->getCurrentFrameTime();
   }

   return curFrameTime;
}

OsStatus MpOutputDeviceManager::getDeviceSamplesPerSec(MpOutputDeviceHandle deviceId,
                                                       uint32_t& samplesPerSec) const
{
   OsStatus ret = OS_NOT_FOUND;
   UtlInt deviceKey(deviceId);
   MpAudioOutputConnection* connectionFound = 
      (MpAudioOutputConnection*) mConnectionsByDeviceId.find(&deviceKey);
   MpOutputDeviceDriver* pDevDriver = 
      (connectionFound) ? connectionFound->getDeviceDriver() : NULL;

   if(pDevDriver)
   {
      samplesPerSec = pDevDriver->getSamplesPerSec();
#ifdef TEST_PRINT
      OsSysLog::add(FAC_MP, PRI_DEBUG,
          "MpOutputDeviceManager::getDeviceSamplesPerSec device sample rate: %d", samplesPerSec);
#endif
      ret = OS_SUCCESS;
   }
   else
   {
       samplesPerSec = mDefaultSamplesPerSecond;
   }
   return ret;
}


OsStatus MpOutputDeviceManager::getDeviceSamplesPerFrame(MpOutputDeviceHandle deviceId,
                                                         uint32_t& samplesPerFrame) const
{
   OsStatus ret = OS_NOT_FOUND;
   UtlInt deviceKey(deviceId);
   MpAudioOutputConnection* connectionFound = 
      (MpAudioOutputConnection*) mConnectionsByDeviceId.find(&deviceKey);
   MpOutputDeviceDriver* pDevDriver = 
      (connectionFound) ? connectionFound->getDeviceDriver() : NULL;

   if(pDevDriver)
   {
      samplesPerFrame = pDevDriver->getSamplesPerFrame();
      ret = OS_SUCCESS;
   }

   return ret;
}

OsMsgDispatcher* MpOutputDeviceManager::getNotificationDispatcher()
{
    OsMsgDispatcher* notifier = NULL;

    // Always use the last one in (we add at the front)
    UtlVoidPtr* firstVoidPtr = (UtlVoidPtr*)mNotifiers.at(0);
    if (firstVoidPtr)
    {
        notifier = (OsMsgDispatcher*)firstVoidPtr->getValue();
    }
    return(notifier);
}

OsStatus MpOutputDeviceManager::addNotificationDispatcher(OsMsgDispatcher* notifyDispatcher)
{
    // do not know if connectionId, streamId need to be set for messages
    OsSysLog::add(FAC_MP, PRI_DEBUG,
        "MpOutputDeviceManager::addNotificationDispatcher dispatcher[%d]: %p\n",
        mNotifiers.entries(),
        notifyDispatcher);

    if (notifyDispatcher)
    {
        // Warn if there is already a dispatcher registered. The current
        // dispatch policy (see getNotificationDispatcher and
        // postNotification) sends each notification only to the most
        // recently added dispatcher; earlier dispatchers are silently
        // shadowed until the new head is removed. A second caller
        // registering here will quietly suppress notifications to the
        // first caller, which is almost always a bug at the call site.
        if (mNotifiers.entries() > 0)
        {
            OsMsgDispatcher* shadowed = getNotificationDispatcher();
            OsSysLog::add(FAC_MP, PRI_WARNING,
                "MpOutputDeviceManager::addNotificationDispatcher: "
                "registering dispatcher %p while %d dispatcher(s) "
                "already registered. New dispatcher will shadow "
                "previous head %p; previous dispatcher(s) will not "
                "receive notifications until this one is removed.",
                notifyDispatcher,
                (int)mNotifiers.entries(),
                shadowed);
        }

        mNotifiers.insertAt(0, new UtlVoidPtr(notifyDispatcher));
    }

    return(notifyDispatcher ? OS_SUCCESS : OS_FAILED);
}

OsStatus MpOutputDeviceManager::removeNotificationDispatcher(OsMsgDispatcher* notifyDispatcher)
{
    OsStatus result = OS_FAILED;
    OsSysLog::add(FAC_MP, PRI_DEBUG,
        "MpOutputDeviceManager::removeNotificationDispatcher dispatcher 1/%d %p\n",
        mNotifiers.entries(),
        notifyDispatcher);

    UtlVoidPtr matchVoidPtr(notifyDispatcher);
    UtlVoidPtr* foundVoidPtr = (UtlVoidPtr*)mNotifiers.remove(&matchVoidPtr);
    if (foundVoidPtr)
    {
        result = OS_SUCCESS;
        delete foundVoidPtr;
        foundVoidPtr = NULL;
    }

    return(result);
}

OsStatus MpOutputDeviceManager::postNotification(const MpResNotificationMsg& msg)
{
    OsStatus status = OS_NOT_FOUND;
    OsMsgDispatcher* notifier = getNotificationDispatcher();
    if (notifier)
    {
        status = notifier->post(msg);
    }
    return(status);
}

/* ============================ INQUIRY =================================== */

UtlBoolean MpOutputDeviceManager::isDeviceEnabled(MpOutputDeviceHandle deviceId) const
{
   UtlBoolean enabledState = FALSE;
   OsReadLock lock(mRwMutex);

   MpAudioOutputConnection* connectionFound = NULL;
   UtlInt deviceKey(deviceId);
   connectionFound =
      (MpAudioOutputConnection*) mConnectionsByDeviceId.find(&deviceKey);
   MpOutputDeviceDriver* deviceDriver = NULL;

   if (connectionFound)
   {
      deviceDriver = connectionFound->getDeviceDriver();
      assert(deviceDriver);
      if (deviceDriver)
      {
         enabledState = 
            deviceDriver->isEnabled();
      }
   }
   return(enabledState);
}

UtlBoolean MpOutputDeviceManager::isDeviceInFallbackMode(MpOutputDeviceHandle deviceId) const
{
   UtlBoolean result = FALSE;
   OsReadLock lock(mRwMutex);

   UtlInt deviceKey(deviceId);
   MpAudioOutputConnection* connectionFound =
      (MpAudioOutputConnection*) mConnectionsByDeviceId.find(&deviceKey);

   if (connectionFound)
   {
      MpOutputDeviceDriver* deviceDriver = connectionFound->getDeviceDriver();
      if (deviceDriver)
      {
         result = deviceDriver->isDeviceHardwareDetached();
      }
   }
   return result;
}

/* //////////////////////////// PROTECTED ///////////////////////////////// */

MpAudioOutputConnection* MpOutputDeviceManager::findConnectionBlocking(
                                                   MpOutputDeviceHandle deviceId,
                                                   int tries) const
{
   UtlInt deviceKey(deviceId);
   MpAudioOutputConnection* connection = NULL;

   for (int i = 0; i < tries; i++)
   {
      // Lookup connection on every iteration, as we may lose it when released
      // lock.
      connection =
         (MpAudioOutputConnection*) mConnectionsByDeviceId.find(&deviceKey);

      // If we couldn't find a connection, or we found the connection
      // and it isn't in use, then no need to continue looping.
      // The loop only continues if a connection was found and in use.
      if ( (connection == NULL) ||
           (connection->getUseCount() == 0))
      {
         break;
      }

      // If the device is found and in use, release the manager lock,
      // wait a small bit, and get the lock again to give the manager a
      // chance to finish what it was doing  with the connection.
      mRwMutex.releaseWrite();
      OsTask::delay(10);
      mRwMutex.acquireWrite();
   }

   if (connection == NULL)
   {
      OsSysLog::add(FAC_MP, PRI_DEBUG,
                     "MpOutputDeviceManager::findConnectionBlocking():"
                     "could not find device with handle=%d\n", 
                     deviceId);
   } else if (connection->getUseCount() > 0)
   {
      OsSysLog::add(FAC_MP, PRI_ERR,
                     "MpOutputDeviceManager::findConnectionBlocking():"
                     "device with handle=%d in use even after %d tries.\n", 
                     deviceId, tries);
   }

   return connection;
}

/* //////////////////////////// PRIVATE /////////////////////////////////// */

/* ============================ FUNCTIONS ================================= */

