//  
// Copyright (C) 2007-2026 SIPez LLC.  All rights reserved.
//
// Copyright (C) 2007 SIPfoundry Inc.
// Licensed by SIPfoundry under the LGPL license.
//
// $$
///////////////////////////////////////////////////////////////////////////////

// Author: Keith Kyzivat <kkyzivat AT SIPez DOT com>


// SYSTEM INCLUDES
#include <os/OsSysLog.h>
//#include <initguid.h>
#include <mmdeviceapi.h>
#include <MMSystem.h>
#include <malloc.h>
#include <Functiondiscoverykeys_devpkey.h>
// APPLICATION INCLUDES
#include <mp/MpidWinMM.h>
#include <mp/MpInputDeviceManager.h>
#include <mp/MpResNotificationMsg.h>
#include <utl/UtlRscTrace.h>
// EXTERNAL FUNCTIONS
extern void showWaveError(char *syscall, int e, int N, int line) ;  // dmaTaskWnt.cpp

// EXTERNAL VARIABLES
// CONSTANTS
// STATIC VARIABLE INITIALIZATIONS

// DEFINES
#if defined(_MSC_VER) && (_MSC_VER < 1300) // if < msvc7 (2003)
#  define CBTYPE DWORD
#else
#  define CBTYPE DWORD_PTR
#endif

#define SAFE_RELEASE(ptr) if ((ptr) != NULL) { (ptr)->Release(); (ptr) = NULL; }

/* //////////////////////////// PUBLIC //////////////////////////////////// */

//
// Convention for mWinMMDeviceId vs mDevHandle (input side):
//
//   mDevHandle = NULL          --> no live wave-in resource (normal when
//                                  disabled, also set on transient error
//                                  paths to release the handle).
//   mWinMMDeviceId = -1        --> this object no longer represents any
//                                  Windows device. Set only at construction
//                                  time when the named device is not found.
//                                  NEVER set this from runtime error paths;
//                                  doing so makes the device permanently
//                                  unrecoverable, defeating USB
//                                  unplug/replug recovery. Mirror of the
//                                  output-side discipline in MpodWinMM.cpp.
//

class MpidWinMM::MpWinInputAudioDeviceNotifier : public IMMNotificationClient
{
public:

    MpWinInputAudioDeviceNotifier(const UtlString& deviceName, 
        MpInputDeviceManager& inputManager,
        UtlBoolean* isOpenPtr,
        volatile LONG* notPresentPostedPtr,
        IMMDeviceEnumerator* deviceEnumeratorPtr) : IMMNotificationClient(),
        mName(deviceName),
        mpInputDeviceManager(&inputManager),
        mpIsOpen(isOpenPtr),
        mpNotPresentPosted(notPresentPostedPtr),
        mDeviceEnumeratorPtr(deviceEnumeratorPtr),
        mRefCount(1)
    {
    };

    ULONG _stdcall AddRef()
    {
        return((ULONG)::InterlockedIncrement(&mRefCount));
    };

    ULONG _stdcall Release()
    {
        ULONG refCount = (ULONG)::InterlockedDecrement(&mRefCount);

        if (refCount == 0)
        {
            delete this;
        }

        return(refCount);
    };

    HRESULT _stdcall QueryInterface(REFIID riid,
                           void** ppvObject)
    {
        HRESULT hr = E_NOINTERFACE;

        if (ppvObject)
        {
            *ppvObject = NULL;

            if ((riid == __uuidof(IUnknown)) ||
                (riid == __uuidof(IMMNotificationClient)))
            {
                *ppvObject = static_cast<IMMNotificationClient*>(this);
                AddRef();
                hr = S_OK;
            }
        }
        else
        {
            hr = E_POINTER;
        }

        return(hr);
    };

    HRESULT _stdcall OnDefaultDeviceChanged(EDataFlow flow,
                                            ERole role,
                                            LPCWSTR defaultDeviceId)
    {
        UtlString flowString("unknown");
        UtlString roleString("unknown");

        switch (flow)
        {
        case EDataFlow::eAll:
            flowString = "all";
            break;

        case EDataFlow::eCapture:
            flowString = "capture";
            break;

        case EDataFlow::EDataFlow_enum_count:
            flowString = "enum_count";
            break;

        case EDataFlow::eRender:
            flowString = "render";
            break;
        }

        switch (role)
        {
        case ERole::eCommunications:
            roleString = "communications";
            break;

        case ERole::eConsole:
            roleString = "console";
            break;

        case ERole::eMultimedia:
            roleString = "multimedia";
            break;

        case ERole::ERole_enum_count:
            roleString = "enum_count";
            break;
        }

        UtlString deviceName;
        // Set to null when no devices available
        if (defaultDeviceId)
        {
            MpidWinMM::getWinNameForDevice(mDeviceEnumeratorPtr, defaultDeviceId, deviceName);
        }

        OsSysLog::add(FAC_AUDIO, PRI_DEBUG,
            "MpWinInputAudioDeviceNotifier::OnDefaultDeviceChanged(%s, %s, \"%s\")",
            flowString.data(),
            roleString.data(),
            deviceName.data());

        return(S_OK);
    };

    HRESULT _stdcall OnDeviceAdded(LPCWSTR addedDeviceId)
    {
        UtlString deviceName;
        MpidWinMM::getWinNameForDevice(mDeviceEnumeratorPtr, addedDeviceId, deviceName);
        OsSysLog::add(FAC_AUDIO, PRI_DEBUG,
            "MpWinInputAudioDeviceNotifier::OnDeviceAdded(%s)",
            deviceName.data());

        return(S_OK);
    };

    HRESULT _stdcall OnDeviceRemoved(LPCWSTR removedDeviceId)
    {
        UtlString deviceName;
        MpidWinMM::getWinNameForDevice(mDeviceEnumeratorPtr, removedDeviceId, deviceName);

        OsSysLog::add(FAC_AUDIO, PRI_DEBUG,
            "MpWinInputAudioDeviceNotifier::OnDeviceRemoved(%s)",
            deviceName.data());

        return(S_OK);
    };

    HRESULT _stdcall OnDeviceStateChanged(LPCWSTR deviceId,
                                 DWORD newState)
    {
        UtlString deviceName;
        MpidWinMM::getWinNameForDevice(mDeviceEnumeratorPtr, deviceId, deviceName);
        UtlString stateString("unknown");
        UtlString flowString("unknown");
        bool posted = false;
        OsStatus status = OS_UNSPECIFIED;

        MpidWinMM::MpAudioEndpointFlow flow = MpidWinMM::MP_FLOW_UNKNOWN;
        bool flowKnown = MpidWinMM::getEndpointDataFlow(mDeviceEnumeratorPtr, deviceId, flow);
        if (flowKnown)
        {
            flowString = (flow == MpidWinMM::MP_FLOW_CAPTURE) ? "capture" :
                         (flow == MpidWinMM::MP_FLOW_RENDER)  ? "render"  : "other";
        }

        switch (newState)
        {
        case DEVICE_STATE_ACTIVE:
            stateString = "active";
            if (!flowKnown)
            {
                OsSysLog::add(FAC_AUDIO, PRI_WARNING,
                    "MpWinInputAudioDeviceNotifier::OnDeviceStateChanged"
                    " could not determine flow for active device %s, skipping",
                    deviceName.data());
                break;
            }
            if (flow != MpidWinMM::MP_FLOW_CAPTURE)
            {
                OsSysLog::add(FAC_AUDIO, PRI_DEBUG,
                    "MpWinInputAudioDeviceNotifier::OnDeviceStateChanged"
                    " skipping non-capture active device %s flow %s",
                    deviceName.data(), flowString.data());
                break;
            }
            if (nameIsSame(deviceName, mName))
            {
                posted = true;
            }
            if (mpInputDeviceManager)
            {
                MpResNotificationMsg msg(MpResNotificationMsg::MPRNM_INPUT_DEVICE_NOW_PRESENT, deviceName);
                status = mpInputDeviceManager->postNotification(msg);
            }
            break;

        case DEVICE_STATE_DISABLED:
            stateString = "disabled";
            break;

        case DEVICE_STATE_NOTPRESENT:
            stateString = "not_present";
            if (nameIsSame(deviceName, mName))
            {
                *mpIsOpen = FALSE;
                posted = true;
            }
            if (!flowKnown)
            {
                OsSysLog::add(FAC_AUDIO, PRI_WARNING,
                    "MpWinInputAudioDeviceNotifier::OnDeviceStateChanged"
                    " could not determine flow for not-present device %s, skipping notification",
                    deviceName.data());
                break;
            }
            if (flow != MpidWinMM::MP_FLOW_CAPTURE)
            {
                OsSysLog::add(FAC_AUDIO, PRI_DEBUG,
                    "MpWinInputAudioDeviceNotifier::OnDeviceStateChanged"
                    " skipping non-capture not-present device %s flow %s",
                    deviceName.data(), flowString.data());
                break;
            }
            if (mpInputDeviceManager)
            {
                // Our own device: post only if the driver has not already
                // posted for this session, and stop it posting later.
                // Other capture devices are reported as before.
                if (posted
                    && InterlockedExchange(mpNotPresentPosted, 1) != 0)
                {
                    break;
                }
                MpResNotificationMsg msg(MpResNotificationMsg::MPRNM_INPUT_DEVICE_NOT_PRESENT, deviceName);
                status = mpInputDeviceManager->postNotification(msg);
            }
            break;

        case DEVICE_STATE_UNPLUGGED:
            stateString = "unplugged";
            break;
        }

        OsSysLog::add(FAC_AUDIO, PRI_DEBUG,
            "MpWinInputAudioDeviceNotifier::OnDeviceStateChanged(%s, %s, %s) same: %s, status: %d",
            deviceName.data(),
            stateString.data(),
            flowString.data(),
            posted ? "true" : "false",
            status);

        return(S_OK);
    };

    HRESULT _stdcall OnPropertyValueChanged(LPCWSTR deviceId,
                                   const PROPERTYKEY key)
    {
        UtlString deviceName;
        MpidWinMM::getWinNameForDevice(mDeviceEnumeratorPtr, deviceId, deviceName);
        
        OsSysLog::add(FAC_AUDIO, PRI_DEBUG,
            "MpWinInputAudioDeviceNotifier::OnPropertyValueChanged(%s, "
            "fmtid.Data1: 0x%08lX pid: %lu)",
            deviceName.data(),
            (unsigned long)key.fmtid.Data1,
            (unsigned long)key.pid);

        return(S_OK);
    };

    UtlString mName;
    MpInputDeviceManager* mpInputDeviceManager;
    UtlBoolean* mpIsOpen;
    volatile LONG* mpNotPresentPosted; ///< The driver's mNotPresentPosted.
    IMMDeviceEnumerator* mDeviceEnumeratorPtr;
    LONG mRefCount;
};

/* ============================ CREATORS ================================== */
// Default constructor
MpidWinMM::MpidWinMM(const UtlString& name, 
                     MpInputDeviceManager& deviceManager,
                     unsigned nInputBuffers)
: MpInputDeviceDriver(name, deviceManager)
, mWinMMDeviceId(-1)
, mDevHandle(NULL)
, mNumInBuffers(nInputBuffers)
, mWaveBufSize(0)  // Unknown until enableDevice()
, mIsOpen(FALSE)
, mnAddBufferFailures(0)
, mCallbackEvent(NULL)
, mWorkerThread(NULL)
, mWorkerExit(0)
, mWorkerStop(0)
, mWorkerInWaveCall(0)
, mGeneration(0)
, mNotPresentPosted(0)
, mLastDisableEscaped(FALSE)
, mEscapeTick(0)
, mFramesPushed(0)
, mStaleDiscarded(0)
, mWaveMemoryInWindows(0)
, mWinAudioDeviceChangeCallback(NULL)
, mDeviceEnumeratorPtr(NULL)
{

    // Need to do this in each thread we call CoCreateInstance
    mDeviceEnumeratorPtr = getWinDeviceEnumerator();
    if (mDeviceEnumeratorPtr != NULL)
    {
        OsSysLog::add(FAC_AUDIO, PRI_DEBUG,
            "MpidWinMM::MpidWinMM: "
            "Got IMMDeviceEnumerator!");
        IMMDeviceCollection* winDeviceCollection = NULL;
        HRESULT result = mDeviceEnumeratorPtr->EnumAudioEndpoints(EDataFlow::eCapture, // input devices
            DEVICE_STATE_ACTIVE,
            &winDeviceCollection);

    
        // TODO: this secion needs abunch of error checking
        UINT winDeviceCount = 0;
        if (result == S_OK && winDeviceCollection)
        {
            result = winDeviceCollection->GetCount(&winDeviceCount);
            
            for (UINT devIndex = 0; devIndex < winDeviceCount; devIndex++)
            {
                IMMDevice* winDevicePtr = NULL;
                result = winDeviceCollection->Item(devIndex, &winDevicePtr);
                if (result == S_OK && winDevicePtr)
                {
                    LPWSTR winDeviceId = NULL;
                    result = winDevicePtr->GetId(&winDeviceId);

                    if (result == S_OK && winDeviceId)
                    {
                        IPropertyStore* winDeviceProperties = NULL;
                        result = winDevicePtr->OpenPropertyStore(STGM_READ, &winDeviceProperties);
                        if (result == S_OK && winDeviceProperties)
                        {
                            PROPVARIANT winDeviceFriendlyName;
                            PropVariantInit(&winDeviceFriendlyName);
                            result = winDeviceProperties->GetValue(PKEY_Device_FriendlyName, &winDeviceFriendlyName);
                            if (result == S_OK)
                            {
                                OsSysLog::add(FAC_AUDIO, PRI_DEBUG,
                                    "MpidWinMM::MpidWinMM: "
                                    "windeviceId[%d]: %ls name: %ls", devIndex, winDeviceId, winDeviceFriendlyName.pwszVal);

                                PropVariantClear(&winDeviceFriendlyName);
                            }
                            SAFE_RELEASE(winDeviceProperties);
                        }
                        CoTaskMemFree(winDeviceId);
                        winDeviceId = NULL;
                    }
                    SAFE_RELEASE(winDevicePtr);
                }
            }
        }
        // The collection itself must be released too, or every driver
        // leaves it (and a Windows handle) behind.
        SAFE_RELEASE(winDeviceCollection);
    }

    // Register derived handler from IMMNotificationClient
    // Register for notification of device hardware availablity
    mWinAudioDeviceChangeCallback = new MpWinInputAudioDeviceNotifier(name, deviceManager, &mIsOpen, &mNotPresentPosted, mDeviceEnumeratorPtr);
    registerDeviceEnumerator(mDeviceEnumeratorPtr, mWinAudioDeviceChangeCallback);

    OsSysLog::add(FAC_AUDIO, PRI_DEBUG,
        "MpidWinMM::MpidWinMM:(name=\"%s\")", name.data());

    // Resolve the WinMM device index from the device name. Same
    // helper is used at the top of enableDevice for renumber
    // recovery; using it here keeps post-construction state
    // identical to what enableDevice would resolve immediately
    // afterward.
    mWinMMDeviceId = resolveDeviceIdByName();

    // Allocate the wave headers and buffer pointers for use with 
    // windows audio routines.  
    //(This does *not* include allocation of the buffers themselves -
    // that is handled in enableDevice, as we don't know the 
    // buffer size (#samplesPerFrame) until then.
    mpWaveHeaders = new WAVEHDR[mNumInBuffers];
    mpWaveBuffers = new LPSTR[mNumInBuffers];
    unsigned i;
    for (i = 0; i < mNumInBuffers; i++)
    {
        mpWaveBuffers[i] = NULL;
    }

    // Worker-thread handoff (MpodWinMM pattern). Pools and worker live
    // for the object's lifetime; enable/disable only gate what the
    // worker may do. Entry pool is sized for every wave buffer in
    // flight plus OPEN/CLOSE messages.
    InitializeSListHead(&mPoolSignaled);
    InitializeSListHead(&mPoolFree);
    for (unsigned n = 0; n < mNumInBuffers + 4; n++)
    {
        WinInAudioDataChain* entry = (WinInAudioDataChain*)
            _aligned_malloc(sizeof(*entry), MEMORY_ALLOCATION_ALIGNMENT);
        if (entry)
        {
            entry->mCbParamMsg = 0;
            entry->mCbParamHdr = NULL;
            entry->mGeneration = 0;
            InterlockedPushEntrySList(&mPoolFree, &entry->ItemEntry);
        }
    }

    mCallbackEvent = CreateEvent(NULL, FALSE, FALSE, NULL);
    mWorkerThread = CreateThread(NULL, 0, ThreadWMMInProc, this, 0, NULL);
    if (mWorkerThread)
    {
        // Note: not REALTIME_PRIORITY_CLASS as MpodWinMM passes; that
        // is a process priority class value and is not valid here.
        SetThreadPriority(mWorkerThread, THREAD_PRIORITY_TIME_CRITICAL);
    }
    else
    {
        OsSysLog::add(FAC_AUDIO, PRI_CRIT,
            "MpidWinMM::MpidWinMM '%s' failed to create worker thread; "
            "device will capture nothing",
            getDeviceName().data());
    }
}

// Destructor
MpidWinMM::~MpidWinMM() 
{
    OsSysLog::add(FAC_AUDIO, PRI_DEBUG,
        "MpidWinMM::~MpidWinMM \"%s\"",
        getDeviceName().data());

    // If we happen to still be enabled at this point, disable the device.
    assert(!isEnabled());
    if (isEnabled())
    {
        disableDevice();
    }

    // Stop the worker before anything it references is freed. The join
    // is bounded: a worker stuck inside a wave call on a dead device
    // must not block process shutdown (the customer's sipxUnInitialize
    // hang). On timeout everything the worker can touch is leaked.
    //
    // SetEvent and the interlocked SLIST are the only signaling MSDN
    // permits from the wave callback; OsEvent/UtlSList must not be used on that path
    UtlBoolean workerJoined = TRUE;
    if (mWorkerThread)
    {
        InterlockedExchange(&mWorkerStop, 1);
        InterlockedExchange(&mWorkerExit, 1);
        if (mCallbackEvent)
        {
            SetEvent(mCallbackEvent);
        }
        workerJoined = (WaitForSingleObject(mWorkerThread,
                            MPID_WINMM_JOIN_TIMEOUT_MS) == WAIT_OBJECT_0);
        if (workerJoined)
        {
            CloseHandle(mWorkerThread);
            mWorkerThread = NULL;
            if (mCallbackEvent)
            {
                CloseHandle(mCallbackEvent);
                mCallbackEvent = NULL;
            }
            // Drain and free both chains.
            WinInAudioDataChain* entry;
            while ((entry = (WinInAudioDataChain*)
                    InterlockedPopEntrySList(&mPoolSignaled)) != NULL)
            {
                _aligned_free(entry);
            }
            while ((entry = (WinInAudioDataChain*)
                    InterlockedPopEntrySList(&mPoolFree)) != NULL)
            {
                _aligned_free(entry);
            }
        }
        else
        {
            // Everything the worker can touch stays allocated. Wave
            // buffers already quarantined by a fire escape were taken
            // out of mpWaveBuffers then, so they are not counted twice.
            long objects = 5;   // thread, event, message pools,
                                // header array, buffer pointer array
            long bytes = (long)(mNumInBuffers
                                * (sizeof(WAVEHDR) + sizeof(LPSTR)));
            for (unsigned i = 0; i < mNumInBuffers; i++)
            {
                if (mpWaveBuffers[i] != NULL)
                {
                    objects++;
                    bytes += (long)mWaveBufSize;
                }
            }
            char what[256];
            char reason[256];
            snprintf(what, sizeof(what),
                "MpidWinMM '%s' worker thread, event, message pools and "
                "wave memory", getDeviceName().data());
            snprintf(reason, sizeof(reason),
                "~MpidWinMM: worker did not exit in %d ms (stuck in a "
                "wave call on a removed device?)",
                MPID_WINMM_JOIN_TIMEOUT_MS);
            UtlRscCount::quarantine(what, objects, bytes, reason, true);
        }
    }

    // NULL after prepareForRetire, which already unregistered and left
    // the notifier allocated on purpose.
    if (mWinAudioDeviceChangeCallback != NULL)
    {
        unregisterDeviceEnumerator(mDeviceEnumeratorPtr, mWinAudioDeviceChangeCallback);
        delete mWinAudioDeviceChangeCallback;
        mWinAudioDeviceChangeCallback = NULL;
    }

    // Release the enumerator getWinDeviceEnumerator created. The
    // CoInitialize made with it is not undone (known, recorded): it belongs
    // to the apartment of whichever thread constructed this driver.
    SAFE_RELEASE(mDeviceEnumeratorPtr);

    // Free the wave buffers and arrays, unless Windows may still own the
    // buffers and headers (releaseWaveMemory quarantines those).
    if (workerJoined)
    {
        releaseWaveMemory("~MpidWinMM", FALSE);
        delete[] mpWaveBuffers;
        delete[] mpWaveHeaders;
        mpWaveBuffers = NULL;
        mpWaveHeaders = NULL;
    }
}


/* ============================ MANIPULATORS ============================== */

OsStatus MpidWinMM::enableDevice(unsigned samplesPerFrame, 
                                 unsigned samplesPerSec, 
                                 MpFrameTime currentFrameTime)
{
    OsStatus status = OS_SUCCESS;

    // A driver whose disable took the fire-escape path is permanently
    // damaged: it holds a leaked, never-closed session whose callback
    // still references this object. It must never run again; recovery
    // is a new driver instance on the same device (the factory's
    // normal path).
    if (mLastDisableEscaped)
    {
        OsSysLog::add(FAC_MP, PRI_ERR,
            "MpidWinMM::enableDevice '%s' refused: driver escaped teardown "
            "%lu ms ago and is retired",
            getDeviceName().data(),
            (unsigned long)(GetTickCount() - mEscapeTick));
        return OS_FAILED;
    }

    // reset the number of addBuffer failures, as we're starting fresh now.
    mnAddBufferFailures = 0;

    // Re-resolve the WinMM device index by name. Windows can
    // renumber devices between construction and now (e.g. USB
    // unplug/replug), so the cached index may be stale or now
    // belong to a different device. Always look up the current
    // index from the current device list. If the named device
    // is not currently enumerated, we treat that as
    // OS_INVALID_STATE -- same behavior as today's
    // not-found-at-construction case.
    int currentId = resolveDeviceIdByName();
    if (currentId != mWinMMDeviceId)
    {
       OsSysLog::add(FAC_MP, PRI_INFO,
          "MpidWinMM::enableDevice: WINDEVICE_RENUMBER detected for "
          "'%s': WinMM index changed from %d to %d. (If you see "
          "this in production logs, the win_device_changes Change 9 "
          "renumber-recovery path is doing real work for this "
          "customer.)",
          getDeviceName().data(),
          mWinMMDeviceId,
          currentId);
    }
    mWinMMDeviceId = currentId;

    {
        UtlString endpointState;
        getEndpointStateForName(mDeviceEnumeratorPtr, getDeviceName(), endpointState);
        OsSysLog::add(FAC_MP, PRI_INFO,
            "MpidWinMM::enableDevice '%s' winMMId: %d of %u, endpoint %s, "
            "starting session %ld",
            getDeviceName().data(), mWinMMDeviceId, waveInGetNumDevs(),
            endpointState.data(), (long)mGeneration + 1);
    }

    // If the device is not valid, let the user know it's bad.
    if (!isDeviceValid())
    {
        return OS_INVALID_STATE;  // perhaps new OsState of OS_RESOURCE_INVALID?
    }

    if (isEnabled())
    {
        return OS_FAILED;
    }

    // A dropped handle that no disable reached may have left the current
    // headers and buffers with Windows. Never reuse them.
    releaseWaveMemory("enableDevice", FALSE);


    // New capture session: advance the generation so any work still
    // queued from a previous session is discarded by the worker, allow
    // the worker to act again, and reclaim any signaled entries so the
    // free pool is at full depth before buffers are added. Order
    // matters: the generation moves before the stop flag clears, so a
    // worker that wakes between the two still discards stale entries.
    InterlockedIncrement(&mGeneration);
    InterlockedExchange(&mWorkerStop, 0);
    // New session: the next departure gets its one notification.
    InterlockedExchange(&mNotPresentPosted, 0);
    PSLIST_ENTRY stale = InterlockedFlushSList(&mPoolSignaled);
    while (stale)
    {
        PSLIST_ENTRY next = stale->Next;
        InterlockedPushEntrySList(&mPoolFree, stale);
        stale = next;
    }

    InterlockedExchange(&mFramesPushed, 0);
    InterlockedExchange(&mStaleDiscarded, 0);

    // Set some wave header stat information.
    mSamplesPerFrame = samplesPerFrame;
    mSamplesPerSec = samplesPerSec;
    mCurrentFrameTime = currentFrameTime;

    // Do stuff to enable device.
    int nChannels = 1;
    WAVEFORMATEX wavFormat;
    wavFormat.wFormatTag = WAVE_FORMAT_PCM;
    wavFormat.nChannels = nChannels;
    wavFormat.nSamplesPerSec = mSamplesPerSec;
    wavFormat.nAvgBytesPerSec = 
        nChannels * mSamplesPerSec * sizeof(MpAudioSample);
    wavFormat.nBlockAlign = (WORD)(nChannels * sizeof(MpAudioSample));
    wavFormat.wBitsPerSample = (WORD)(sizeof(MpAudioSample) * 8);
    wavFormat.cbSize = 0;

    // Tell windows to open the input audio device.  This doesn't
    // tell it to send the data to our callback yet, just to get it ready
    // to do so..
    MMRESULT res = waveInOpen(&mDevHandle, mWinMMDeviceId,
                              &wavFormat,
                              (CBTYPE)waveInCallbackStatic,
                              (CBTYPE)this, 
                              CALLBACK_FUNCTION);
    if (res != MMSYSERR_NOERROR)
    {
        // If waveInOpen failed, print out the error info,
        // invalidate the handle, and the device driver itself,
        status = OS_FAILED;
        showWaveError("MpidWinMM::enableDevice", res, -1, __LINE__);
        // The handle is undefined after a failed open: never close it.
        mDevHandle = NULL;
        // mWinMMDeviceId intentionally NOT cleared (see file header
        // comment): waveInOpen failure does not prove the device is
        // gone.

        // and return OS_FAILED.
        return status;
    }


    // From here until a successful waveInClose, Windows may hold our
    // headers and buffers. See mWaveMemoryInWindows.
    InterlockedExchange(&mWaveMemoryInWindows, 1);

    // Allocate the buffers we are going to use to receive audio data from
    // the windows audio input callback.
    // Calculate the buffer length we're going to use. 
    // number of samples per frame * sample size in bytes
    mWaveBufSize = mSamplesPerFrame * sizeof(MpAudioSample); 
    unsigned i;
    for (i = 0; i < mNumInBuffers; i++)
    {
        mpWaveBuffers[i] = new char[mWaveBufSize];
    }


    // Setup the buffers so windows can stuff them full of audio
    // when it becomes available from this audio input device.
    WAVEHDR* pWaveHdr = NULL;
    for (i=0; i < mNumInBuffers; i++) 
    {
        pWaveHdr = initWaveHeader(i);

        res = waveInPrepareHeader(mDevHandle, pWaveHdr, sizeof(WAVEHDR));
        if (res != MMSYSERR_NOERROR)
        {
            showWaveError("waveInPrepareHeader", res, i, __LINE__);
            // Headers 0..i-1 are prepared and queued.
            releaseFailedEnable(i, "enableDevice (prepare)");
            // mWinMMDeviceId intentionally NOT cleared.
            return OS_FAILED;
        }
        res = waveInAddBuffer(mDevHandle, pWaveHdr, sizeof(WAVEHDR));
        if (res != MMSYSERR_NOERROR)
        {
            showWaveError("waveInAddBuffer", res, i, __LINE__);
            // Header i is prepared but not queued.
            releaseFailedEnable(i + 1, "enableDevice (add buffer)");
            // mWinMMDeviceId intentionally NOT cleared.
            return OS_FAILED;
        }
    }

    // Tell windows to start sending audio data to the callback.
    res = waveInStart(mDevHandle);
    if (res != MMSYSERR_NOERROR)
    {
        // If waveInStart failed, print out the error info,
        // invalidate the handle and the device driver itself,
        status = OS_FAILED;
        showWaveError("waveInStart", res, -1, __LINE__);
        releaseFailedEnable(mNumInBuffers, "enableDevice (start)");
        // mWinMMDeviceId intentionally NOT cleared.

        // and return OS_FAILED.
        return status;
    }

    // If enableDevice failed, return indicating failure.
    if (status == OS_SUCCESS)
    {
        mIsEnabled = TRUE;
    }

    return status;
}

OsStatus MpidWinMM::disableDevice()
{
    OsStatus status = OS_SUCCESS;

    MMRESULT   res;
    
    if (!isDeviceValid() || !isEnabled())
    {
        return OS_FAILED;
    }

    // Indicate we are no longer enabled -- Do this first,
    // since we'll be partially disabled from here on out.
    // It is very important that this happen *before* waveInReset,
    // as the callback will continue to add and process buffers
    // while waveInReset is called causing a deadlock.
    mIsEnabled = FALSE;

    // Forensic entry line. MMDevice state only -- no WinMM call here,
    // because a stuck worker could make one block before the escape
    // logic below ever runs.
    {
        UtlString endpointState;
        DWORD lookupStart = GetTickCount();
        getEndpointStateForName(mDeviceEnumeratorPtr, getDeviceName(), endpointState);
        DWORD lookupMs = GetTickCount() - lookupStart;
        OsSysLog::add(FAC_MP, PRI_INFO,
            "MpidWinMM::disableDevice '%s' winMMId: %d, endpoint %s "
            "(lookup %lu ms), session %ld: frames pushed %ld, "
            "addBuffer failures %u, stale discarded %ld",
            getDeviceName().data(), mWinMMDeviceId, endpointState.data(),
            (unsigned long)lookupMs, (long)mGeneration, (long)mFramesPushed,
            mnAddBufferFailures, (long)mStaleDiscarded);
    }

    // Stop the worker and join it before any wave teardown call. The
    // measured failure (customer dump; probe matrix 2026-09-08): a
    // reset issued while another thread is inside a wave call wedges
    // WinMM process-wide. With the worker joined, reset during a real
    // device departure returns in under a millisecond (12/12 clean).
    InterlockedExchange(&mWorkerStop, 1);
    SetEvent(mCallbackEvent);
    UtlBoolean workerIdle =
        (mWorkerThread == NULL)
        || (WaitForSingleObject(mWorkerThread, 0) == WAIT_OBJECT_0);
    if (!workerIdle)
    {
        // The worker is live; wait for it to see the stop flag and
        // park. It cannot be joined (it is constructor-lifetime), so
        // wait for it to drain: it processes nothing after mWorkerStop
        // and makes no wave call after seeing it, so one bounded wait
        // covers the longest legitimate stay -- one waveInAddBuffer
        // plus one pushFrame under manager-lock contention.
        DWORD waited = 0;
        while (waited < MPID_WINMM_JOIN_TIMEOUT_MS)
        {
            if (InterlockedCompareExchange(&mWorkerInWaveCall, 0, 0) == 0)
            {
                break;
            }
            Sleep(5);
            waited += 5;
        }

        if (waited > 0)
        {
            OsSysLog::add(FAC_MP, PRI_WARNING,
                "MpidWinMM::disableDevice '%s' worker was inside a wave call "
                "at disable; waited %lu ms (%s)",
                getDeviceName().data(), (unsigned long)waited,
                waited >= MPID_WINMM_JOIN_TIMEOUT_MS ? "did not return; escaping"
                                                     : "returned");
        }

        if (waited >= MPID_WINMM_JOIN_TIMEOUT_MS)
        {
            // Fire escape: the worker is stuck inside a wave call on
            // this device (misbehaving driver). Issuing waveInReset
            // now would wedge WinMM for the whole process (measured:
            // 6/6, unrecoverable). Skip all teardown, leak the handle
            // and buffers, and mark this driver for retirement -- it
            // must never be deleted (see
            // MpInputDeviceManager::removeAllDevices).
            mLastDisableEscaped = TRUE;
            mEscapeTick = GetTickCount();
            OsSysLog::add(FAC_MP, PRI_CRIT,
                "MpidWinMM::disableDevice '%s' worker stuck in a wave "
                "call for %d ms; skipping waveInReset/waveInClose, "
                "abandoning handle %p; driver must be retired, not "
                "deleted",
                getDeviceName().data(), MPID_WINMM_JOIN_TIMEOUT_MS,
                (void*)mDevHandle);
            mDevHandle = NULL;
            // The handle was never closed: Windows and the stuck worker
            // may still use the headers and buffers.
            releaseWaveMemory("disableDevice (escape)", TRUE);
            // mWinMMDeviceId intentionally NOT cleared.
            return OS_SUCCESS;
        }
    }

    // The wave calls below can block indefinitely when the underlying
    // device has been removed. Log around each one so a stall can be
    // located from the log alone. OsSysLog::add is asynchronous and
    // written by a separate task, so these survive a blocked caller.
    OsSysLog::add(FAC_MP, PRI_NOTICE,
        "MpidWinMM::disableDevice '%s' entry, mDevHandle: %p winMMId: %d",
        getDeviceName().data(), mDevHandle, mWinMMDeviceId);

    // mDevHandle may be NULL here if the wave device experienced a
    // failure (NODRIVER, callback-cascade, etc.) and was nulled by an
    // error path before disableDevice was reached. That is NOT a
    // reason to short-circuit cleanup -- the wave handle is gone but
    // the allocated mpWaveBuffers and sample-rate state still need to
    // be reset for a clean post-disable state.
    if (mDevHandle == NULL)
    {
        OsSysLog::add(FAC_MP, PRI_NOTICE,
                      "MpidWinMM::disableDevice: handle was already "
                      "NULL (prior failure?); proceeding with "
                      "non-wave cleanup.");
    }

    // Reset performs a stop, resets the buffers, and marks them
    // for being sent to the callback.
    // The remaining data in the windows buffers *IS* sent to the callback,
    // So be sure to watch for it and drop it on the floor.
    if (mDevHandle)
    {
        OsSysLog::add(FAC_MP, PRI_NOTICE,
           "MpidWinMM::disableDevice calling waveInReset");
        res = waveInReset(mDevHandle);
        if (res != MMSYSERR_NOERROR)
        {
            showWaveError("waveInReset", res, -1, __LINE__);
        } 

        OsSysLog::add(FAC_MP, PRI_NOTICE, "MpidWinMM::disableDevice waveInReset returned");
    }

    // Must unprepare the headers after a reset, but before the device is closed
    // (if this is done after waveInClose, mDevHandle will be invalid and 
    // MMSYSERR_INVALHANDLE will be returned.
    OsSysLog::add(FAC_MP, PRI_NOTICE,
        "MpidWinMM::disableDevice unpreparing %d headers", mNumInBuffers);
    unsigned i;
    for (i=0; i < mNumInBuffers; i++) 
    {
        res = waveInUnprepareHeader(mDevHandle, &mpWaveHeaders[i], sizeof(WAVEHDR));
        if (res != MMSYSERR_NOERROR)
        {
            showWaveError("waveInUnprepareHeader", res, i, __LINE__);
        }
    }

    if (mDevHandle)
    {
        OsSysLog::add(FAC_MP, PRI_NOTICE, "MpidWinMM::disableDevice calling waveInClose");
    }
    closeWaveHandle("disableDevice");

    // Free the buffers allocated in enableDevice(), or quarantine them if
    // the handle was dropped or its close failed: Windows may still write
    // into them.
    releaseWaveMemory("disableDevice", FALSE);

    // Clear out all the wave header information.
    mSamplesPerFrame = 0;
    mSamplesPerSec = 0;
    mCurrentFrameTime = 0;

    OsSysLog::add(FAC_MP, PRI_NOTICE,
        "MpidWinMM::disableDevice '%s' exit, status: %d",
        getDeviceName().data(), status);

    return status;
}

/* ============================ ACCESSORS ================================= */

/* ////////////////////////// PUBLIC STATIC ///////////////////////////////// */
UtlString MpidWinMM::getDefaultDeviceName()
{
   UtlString devName = "";

   // Get windows default input device name
   unsigned nDevs = waveInGetNumDevs();
   if (nDevs == 0)
   {
      OsSysLog::add(FAC_AUDIO, PRI_ERR, 
                    "MpidWinMM::getDefaultDeviceName: "
                    "No input audio devices present!");
   }
   //assert(nDevs != 0);  // This assert is preventing CI builds from running unit tests (CI machines don't have audio devices)

   MMRESULT wavResult = MMSYSERR_NOERROR;
   WAVEINCAPS devCaps;
   int defaultWinDeviceId = 0;
   wavResult = 
      waveInGetDevCaps(defaultWinDeviceId, &devCaps, sizeof(devCaps));
   if (wavResult != MMSYSERR_NOERROR)
   {
      OsSysLog::add(FAC_AUDIO, PRI_ERR, 
                    "MpodWinMM::getDefaultDeviceName: "
                    "Couldn't get default input device capabilities!");
      showWaveError("WINDOWS_DEFAULT_DEVICE_HACK",
                    wavResult, -1, __LINE__);
   }
   else
   {
      devName = devCaps.szPname;
   }
   // assert(wavResult == MMSYSERR_NOERROR); // This assert is preventing CI builds from running unit tests (CI machines don't have audio devices)
   return devName;
}


/* ============================ INQUIRY =================================== */

UtlBoolean MpidWinMM::isDeviceHardwareDetached() const
{
    return (mIsEnabled && !mIsOpen);
}

/* //////////////////////////// PROTECTED ///////////////////////////////// */

WAVEHDR* MpidWinMM::initWaveHeader(int n)
{
    assert((n >= 0) && (n < (int)mNumInBuffers));
    assert(mpWaveHeaders != NULL);
    assert((mpWaveBuffers != NULL) && (mpWaveBuffers[n] != NULL));
    WAVEHDR* pWave_hdr = &(mpWaveHeaders[n]);

    // zero out the wave buffer.
    memset(mpWaveBuffers[n], 0, mWaveBufSize);

    // Set wave header data to initial values.
    pWave_hdr->lpData = mpWaveBuffers[n];
    pWave_hdr->dwBufferLength = mWaveBufSize;
    pWave_hdr->dwBytesRecorded = 0;  // Filled in by wave functions
    pWave_hdr->dwUser = n;
    pWave_hdr->dwFlags = 0;
    pWave_hdr->dwLoops = 0;
    pWave_hdr->lpNext = NULL;
    pWave_hdr->reserved = 0;

    return pWave_hdr;
}

void CALLBACK 
MpidWinMM::waveInCallbackStatic(HWAVEIN hwi,
                                UINT uMsg, 
                                void* dwInstance,
                                void* dwParam1, 
                                void* dwParam2)
{
    assert(dwInstance != NULL);
    MpidWinMM* iddWntPtr = (MpidWinMM*)dwInstance;
    // After a fire escape mDevHandle is NULL while the leaked session
    // keeps delivering; that is expected, not a mismatch.
    assert((uMsg == WIM_OPEN) || (iddWntPtr->mDevHandle == NULL)
           || (hwi == iddWntPtr->mDevHandle));

    // MSDN permits only SetEvent, the Interlocked family and a short
    // list of other calls from this callback; wave calls, locks,
    // allocation and logging are forbidden here and deadlock
    // waveInReset against a departing device. That is why this path
    // uses raw SetEvent and the interlocked SLIST rather than
    // OsEvent/UtlSList: the portable wrappers are not callback-safe,
    // and the restriction is the entire reason ThreadWMMInProc exists.
    if (uMsg == WIM_OPEN)
    {
        iddWntPtr->mIsOpen = TRUE;
    }
    else if (uMsg == WIM_CLOSE)
    {
        iddWntPtr->mIsOpen = FALSE;
    }
    else if (uMsg == WIM_DATA && iddWntPtr->mIsOpen)
    {
        WinInAudioDataChain* entry = (WinInAudioDataChain*)
            InterlockedPopEntrySList(&iddWntPtr->mPoolFree);
        if (entry)
        {
            entry->mCbParamMsg = uMsg;
            entry->mCbParamHdr = (WAVEHDR*)dwParam1;
            entry->mGeneration = iddWntPtr->mGeneration;
            InterlockedPushEntrySList(&iddWntPtr->mPoolSignaled,
                                      &entry->ItemEntry);
            SetEvent(iddWntPtr->mCallbackEvent);
        }
        // else: free pool exhausted, which cannot happen with the pool
        // sized mNumInBuffers+4; the header stays with WinMM until
        // reset reclaims it.
    }
}

// Worker thread. All wave calls and all pushFrame calls happen here,
// never on WinMM's callback thread (MpodWinMM pattern; see the comment
// in waveInCallbackStatic). The thread lives for the driver object's
// lifetime; mWorkerStop gates activity per enable/disable session and
// mWorkerExit ends the thread at destruction.
DWORD WINAPI MpidWinMM::ThreadWMMInProc(LPVOID lpMessage)
{
    MpidWinMM* pDrv = (MpidWinMM*)lpMessage;
    assert(pDrv != NULL);

    while (InterlockedCompareExchange(&pDrv->mWorkerExit, 0, 0) == 0)
    {
        WaitForSingleObject(pDrv->mCallbackEvent, INFINITE);
        if (InterlockedCompareExchange(&pDrv->mWorkerExit, 0, 0) != 0)
        {
            break;
        }

        // Detach everything queued so far in one atomic operation,
        // then reverse the LIFO chain so frames are pushed in arrival
        // order. Entries pushed during processing land in the next
        // flush, so each entry is reversed exactly once and batch
        // order is arrival order.
        PSLIST_ENTRY chain = InterlockedFlushSList(&pDrv->mPoolSignaled);
        PSLIST_ENTRY reversed = NULL;
        while (chain)
        {
            PSLIST_ENTRY next = chain->Next;
            chain->Next = reversed;
            reversed = chain;
            chain = next;
        }

        while (reversed)
        {
            WinInAudioDataChain* entry = (WinInAudioDataChain*)reversed;
            reversed = reversed->Next;

            if (InterlockedCompareExchange(&pDrv->mWorkerStop, 0, 0) == 0
                && entry->mGeneration
                   == InterlockedCompareExchange(&pDrv->mGeneration, 0, 0)
                && entry->mCbParamMsg == WIM_DATA)
            {
                pDrv->finalizeProcessedHeader(entry->mCbParamHdr);
            }
            else
            {
                InterlockedIncrement(&pDrv->mStaleDiscarded);
            }

            // Stale-generation, post-stop and non-DATA entries fall
            // through untouched: the header is never recycled into a
            // handle it did not come from.
            entry->mCbParamMsg = 0;
            entry->mCbParamHdr = NULL;
            InterlockedPushEntrySList(&pDrv->mPoolFree, &entry->ItemEntry);
        }
    }
    return 0;
}

void MpidWinMM::finalizeProcessedHeader(WAVEHDR* pWaveHdr)
{
    // A header outside the current array belongs to a handle whose wave
    // memory was quarantined (releaseWaveMemory). Never read it, and never
    // recycle it into the current handle.
    uintptr_t hdrAddr = (uintptr_t)pWaveHdr;
    uintptr_t arrayAddr = (uintptr_t)mpWaveHeaders;
    if (mpWaveHeaders == NULL || hdrAddr < arrayAddr
        || hdrAddr >= arrayAddr + mNumInBuffers * sizeof(WAVEHDR))
    {
        InterlockedIncrement(&mStaleDiscarded);
        return;
    }

    assert(pWaveHdr != NULL);
    assert(pWaveHdr->lpData != NULL);
    assert(pWaveHdr->dwBufferLength
           == (mSamplesPerFrame*sizeof(MpAudioSample)));

    if (!mIsEnabled)
    {
        OsSysLog::add(FAC_MP, PRI_DEBUG,
            "MpidWinMM::finalizeProcessedHeader input device: %d (%s) disabled",
            getDeviceId(), getDeviceName().data());
        return;
    }

#ifdef TEST_PRINT
    OsSysLog::add(FAC_MP, PRI_DEBUG,
        "MpidWinMM::finalizeProcessedHeader got frame device: %d (%s)",
        getDeviceId(), getDeviceName().data());
#endif

    mpInputDeviceManager->pushFrame(mDeviceId,
                                    mSamplesPerFrame,
                                    (MpAudioSample*)pWaveHdr->lpData,
                                    mCurrentFrameTime);
    mCurrentFrameTime += (mSamplesPerFrame*1000)/mSamplesPerSec;
    InterlockedIncrement(&mFramesPushed);

    // Raise the in-call flag BEFORE checking the stop flag.
    // disableDevice sets mWorkerStop and then waits for mWorkerInWaveCall
    // to be 0. With both flags interlocked, either disable sees this call
    // and waits for it, or this call sees the stop and makes no wave call.
    // Checking the stop flag first left a window in which disable saw no
    // call and issued waveInReset while waveInAddBuffer was starting.
    // disableDevice may also have set the stop flag while pushFrame was
    // blocked on manager locks.
    InterlockedExchange(&mWorkerInWaveCall, 1);
    if (InterlockedCompareExchange(&mWorkerStop, 0, 0) != 0)
    {
        InterlockedExchange(&mWorkerInWaveCall, 0);
        return;
    }

    MMRESULT res = waveInAddBuffer(mDevHandle, pWaveHdr, sizeof(WAVEHDR));
    UtlBoolean addFailed = (res != MMSYSERR_NOERROR
        && InterlockedCompareExchange(&mWorkerStop, 0, 0) == 0);
    if (addFailed)
    {
        showWaveError("waveInAddBuffer", res, -1, __LINE__);
        mnAddBufferFailures++;
        if (mnAddBufferFailures >= mNumInBuffers)
        {
            // Still inside the in-call bracket, so this close can never
            // overlap a waveInReset from disableDevice. A failed close
            // leaves the memory with Windows; disableDevice then
            // quarantines it.
            closeWaveHandle("finalizeProcessedHeader");
            // mWinMMDeviceId intentionally NOT cleared.
        }
    }
    InterlockedExchange(&mWorkerInWaveCall, 0);

    if (addFailed)
    {
        if (res == MMSYSERR_NODRIVER)
        {
            mIsOpen = FALSE;
            // Post once per departure. Every buffer still queued fails the
            // same way (32 per departure on a Bluetooth disconnect), and
            // mIsOpen cannot say whether anyone has posted: WinMM may
            // already have cleared it through WIM_CLOSE. Whoever flips
            // mNotPresentPosted first -- this path, or the watcher for a
            // NOTPRESENT departure of this device -- posts; enableDevice
            // re-arms it.
            if (InterlockedExchange(&mNotPresentPosted, 1) == 0)
            {
                MpResNotificationMsg msg(
                    MpResNotificationMsg::MPRNM_INPUT_DEVICE_NOT_PRESENT,
                    getDeviceName());
                /*OsStatus status =*/ mpInputDeviceManager->postNotification(msg);
            }
        }
    }
}

/* //////////////////////////// PRIVATE /////////////////////////////////// */

void MpidWinMM::prepareForRetire()
{
    // The notifier holds the device manager, which is deleted after the
    // retire. Stop its notifications. The notifier itself stays
    // allocated: a notification may be running on a COM thread now.
    if (mWinAudioDeviceChangeCallback != NULL)
    {
        unregisterDeviceEnumerator(mDeviceEnumeratorPtr, mWinAudioDeviceChangeCallback);
        mWinAudioDeviceChangeCallback = NULL;

        char what[256];
        snprintf(what, sizeof(what), "MpidWinMM '%s' device watcher",
                 getDeviceName().data());
        UtlRscCount::quarantine(what, 1,
            (long)sizeof(MpWinInputAudioDeviceNotifier),
            "driver retired; unregistered, a notification may still be "
            "running", false);
    }
}

UtlBoolean MpidWinMM::closeWaveHandle(const char* where)
{
    if (mDevHandle == NULL)
    {
        return InterlockedCompareExchange(&mWaveMemoryInWindows, 0, 0) == 0;
    }

    HWAVEIN handle = mDevHandle;
    MMRESULT res = waveInClose(handle);
    mDevHandle = NULL;
    if (res == MMSYSERR_NOERROR)
    {
        // Windows has returned every header and buffer.
        InterlockedExchange(&mWaveMemoryInWindows, 0);
        return TRUE;
    }

    showWaveError("waveInClose", res, -1, __LINE__);
    OsSysLog::add(FAC_MP, PRI_WARNING,
        "MpidWinMM::%s '%s' waveInClose(%p) failed (%d); handle dropped, "
        "its headers and buffers stay with Windows",
        where, getDeviceName().data(), (void*)handle, (int)res);
    return FALSE;
}

void MpidWinMM::releaseWaveMemory(const char* where, UtlBoolean critical)
{
    unsigned i;
    if (InterlockedCompareExchange(&mWaveMemoryInWindows, 0, 0) == 0)
    {
        for (i = 0; i < mNumInBuffers; i++)
        {
            delete[] mpWaveBuffers[i];
            mpWaveBuffers[i] = NULL;
        }
        return;
    }

    // Windows may still write into these: leak the buffers and the header
    // array, and continue on a fresh header array so an abandoned handle
    // and a new one never share a header.
    long objects = 1;
    long bytes = (long)(mNumInBuffers * sizeof(WAVEHDR));
    for (i = 0; i < mNumInBuffers; i++)
    {
        if (mpWaveBuffers[i] != NULL)
        {
            objects++;
            bytes += (long)mWaveBufSize;
            mpWaveBuffers[i] = NULL;
        }
    }
    WAVEHDR* pFreshHeaders = new WAVEHDR[mNumInBuffers];
    memset(pFreshHeaders, 0, mNumInBuffers * sizeof(WAVEHDR));
    mpWaveHeaders = pFreshHeaders;
    InterlockedExchange(&mWaveMemoryInWindows, 0);

    char what[256];
    char reason[256];
    snprintf(what, sizeof(what), "MpidWinMM '%s' wave buffers and header array",
             getDeviceName().data());
    snprintf(reason, sizeof(reason), "%s: %s", where,
             critical ? "disable escaped; a worker is stuck in a wave call on the handle"
                      : "wave handle not closed; Windows may still write into them");
    UtlRscCount::quarantine(what, objects, bytes, reason, critical ? true : false);
}

void MpidWinMM::releaseFailedEnable(unsigned nPrepared, const char* where)
{
    // The worker must not act on anything the reset returns: those headers
    // belong to a session that never started. No data arrives before
    // waveInStart, so nothing is in progress on the worker here.
    InterlockedExchange(&mWorkerStop, 1);

    OsSysLog::add(FAC_MP, PRI_WARNING,
        "MpidWinMM::%s '%s' failed; releasing the partial session "
        "(%u headers prepared)",
        where, getDeviceName().data(), nPrepared);

    MMRESULT res;
    if (mDevHandle != NULL)
    {
        res = waveInReset(mDevHandle);
        if (res != MMSYSERR_NOERROR)
        {
            showWaveError("waveInReset", res, -1, __LINE__);
        }
        for (unsigned i = 0; i < nPrepared && i < mNumInBuffers; i++)
        {
            res = waveInUnprepareHeader(mDevHandle, &mpWaveHeaders[i], sizeof(WAVEHDR));
            if (res != MMSYSERR_NOERROR)
            {
                showWaveError("waveInUnprepareHeader", res, i, __LINE__);
            }
        }
    }
    closeWaveHandle(where);
    releaseWaveMemory(where, FALSE);
}

int MpidWinMM::resolveDeviceIdByName()
{
    // Walk WinMM's current waveIn device enumeration looking for
    // a device whose Pname matches our mName (the UtlString base).
    // Returns the current index (>= 0) on match, or -1 if no
    // match. Always re-queries Windows; never consults a cached
    // value. Used at construction and at the top of every
    // enableDevice call so the driver is robust to Windows
    // renumbering devices across unplug/replug.
    //
    // Continues walking after the first match to detect Pname
    // collisions (typically caused by MAXPNAMELEN truncation
    // collapsing distinct device names into the same string).
    // Logs a warning if a collision is found; first match still
    // wins, matching constructor behavior.
    UINT nDevs = waveInGetNumDevs();
    WAVEINCAPS devCaps;
    int firstMatchIdx = -1;
    for (UINT i = 0; i < nDevs; i++)
    {
        MMRESULT res = waveInGetDevCaps(i, &devCaps, sizeof(devCaps));
        if (res != MMSYSERR_NOERROR)
        {
            // Skip this index; one bad device should not prevent
            // discovery of others.
            continue;
        }
        if (strncmp(getDeviceName().data(), devCaps.szPname, MAXPNAMELEN) == 0)
        {
            if (firstMatchIdx < 0)
            {
                firstMatchIdx = (int)i;
            }
            else
            {
                // Multiple WinMM entries report the same szPname.
                // szPname is MAXPNAMELEN (32) chars including null,
                // so distinct device names that share a 31-char
                // prefix collapse into one string here. The first
                // match wins (matching constructor behavior), but
                // the choice is ambiguous: the application may have
                // intended a different device than the one we are
                // about to use.
                OsSysLog::add(FAC_MP, PRI_WARNING,
                   "MpidWinMM::resolveDeviceIdByName: device name "
                   "'%s' matches multiple WinMM entries (at least "
                   "indices %d and %d). Likely szPname truncation "
                   "(MAXPNAMELEN=%d). Using first match (%d). The "
                   "application may be opening a different device "
                   "than intended. Possible workaround: rename the "
                   "devices in Windows Sound settings to differ "
                   "within the first %d characters; this works on "
                   "some systems but depends on whether the driver "
                   "populates szPname from the editable friendly "
                   "name.",
                   getDeviceName().data(),
                   firstMatchIdx, (int)i, MAXPNAMELEN, firstMatchIdx,
                   MAXPNAMELEN - 1);
                break;  // one warning is enough
            }
        }
    }
    return firstMatchIdx;
}

IMMDeviceEnumerator* MpidWinMM::getWinDeviceEnumerator()
{
    IMMDeviceEnumerator* deviceEnumeratorPtr = NULL;

    HRESULT result = CoInitialize(NULL);
    if (result != S_OK)
    {
        OsSysLog::add(FAC_AUDIO, PRI_ERR,
            "MpidWinMM::getWinDeviceEnumeratpr CoInitialize failed with error: %p", result);
    }

    // TODO This should be done once, per thread???

    result = CoCreateInstance(__uuidof(MMDeviceEnumerator),
        NULL,
        CLSCTX_INPROC_SERVER, //CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator),
        (void**)& deviceEnumeratorPtr);
    if(result != S_OK || deviceEnumeratorPtr == NULL)
    {
        OsSysLog::add(FAC_AUDIO, PRI_ERR,
            "MpidWinMM::getWinDeviceEnumeratpr: "
            "Couldn't get IMMDeviceEnumerator result: %p!", result);
    }

    return(deviceEnumeratorPtr);
}

void MpidWinMM::registerDeviceEnumerator(IMMDeviceEnumerator* deviceEnumeratorPtr, IMMNotificationClient* winAudioDeviceChangeCallback)
{
    if (deviceEnumeratorPtr)
    {
        HRESULT result = deviceEnumeratorPtr->RegisterEndpointNotificationCallback(winAudioDeviceChangeCallback);
        if (result != S_OK)
        {
            OsSysLog::add(FAC_AUDIO, PRI_ERR,
                "MpidWinMM::registerDeviceEnumerator: "
                "Couldn't RegisterEndpointNotificationCallback result: %u!", result);
        }
        else
        {
            OsSysLog::add(FAC_AUDIO, PRI_DEBUG,
                "MpidWinMM::registerDeviceEnumerator: "
                "RegisterEndpointNotificationCallback succeeded!");
        }
    }
    else
    {
        OsSysLog::add(FAC_AUDIO, PRI_ERR,
            "MpidWinMM::registerDeviceEnumerator NULL deviceEnumeratorPtr unable to register mWinAudioDeviceChangeCallback");
    }
}

void MpidWinMM::unregisterDeviceEnumerator(IMMDeviceEnumerator* deviceEnumeratorPtr, IMMNotificationClient* winAudioDeviceChangeCallback)
{
    if (winAudioDeviceChangeCallback)
    {
        if (deviceEnumeratorPtr)
        {
            HRESULT result = deviceEnumeratorPtr->UnregisterEndpointNotificationCallback(winAudioDeviceChangeCallback);
            if (result != S_OK)
            {
                OsSysLog::add(FAC_AUDIO, PRI_ERR,
                    "MpidWinMM::unregisterDeviceEnumerator: "
                    "Couldn't UnregisterEndpointNotificationCallback result: %u!", result);
            }
            else
            {
                OsSysLog::add(FAC_AUDIO, PRI_DEBUG,
                    "MpidWinMM::unregisterDeviceEnumerator: "
                    "UnregisterEndpointNotificationCallback succeeded!");
            }
        }
        else
        {
            OsSysLog::add(FAC_AUDIO, PRI_ERR,
                "MpidWinMM::unregisterDeviceEnumerator NULL deviceEnumeratorPtr unable to unregister mWinAudioDeviceChangeCallback");
        }
    }
    else
    {
        OsSysLog::add(FAC_AUDIO, PRI_ERR,
            "MpidWinMM::unregisterDeviceEnumerator NULL winAudioDeviceChangeCallback unable to unregister mWinAudioDeviceChangeCallback");
    }
}

void MpidWinMM::getWinNameForDevice(IMMDeviceEnumerator* deviceEnumeratorPtr, const LPCWSTR winDeviceId, UtlString& deviceName)
{
    deviceName = "";
    if (deviceEnumeratorPtr)
    {
        IMMDevice* winDevicePtr = NULL;
        HRESULT result = deviceEnumeratorPtr->GetDevice(winDeviceId, &winDevicePtr);
        if (result == S_OK && winDevicePtr)
        {
            IPropertyStore* winDeviceProperties = NULL;
            result = winDevicePtr->OpenPropertyStore(STGM_READ, &winDeviceProperties);
            if (result == S_OK && winDeviceProperties)
            {
                PROPVARIANT winDeviceFriendlyName;
                PropVariantInit(&winDeviceFriendlyName);
                result = winDeviceProperties->GetValue(PKEY_Device_FriendlyName, &winDeviceFriendlyName);
                if (result == S_OK)
                {
                    char deviceNameChar[256];
                    deviceNameChar[0] = '\0';
                    int bytes = WideCharToMultiByte(
                        CP_UTF8,
                        0,
                        winDeviceFriendlyName.pwszVal,
                        -1,
                        deviceNameChar,
                        sizeof(deviceNameChar),
                        NULL,
                        NULL);
                    
                    if (bytes > 1)
                    {
                        deviceName = deviceNameChar;
                        
                        OsSysLog::add(FAC_AUDIO, PRI_DEBUG,
                            "MpidWinMM::getWinNameForDevice: "
                            "windeviceId: %ls name: %s", winDeviceId, deviceNameChar);
                    }
                    else
                    {
                        DWORD err = GetLastError();
                        OsSysLog::add(FAC_AUDIO, PRI_ERR,
                            "MpidWinMM::getWinNameForDevice: "
                            "windeviceId: %ls WideCharToMultiByte failed bytes: %d err: %lu",
                            winDeviceId, bytes, (unsigned long)err);
                    }

                    PropVariantClear(&winDeviceFriendlyName);
                }
                SAFE_RELEASE(winDeviceProperties);
            }
            SAFE_RELEASE(winDevicePtr);
        }
        else
        {
            OsSysLog::add(FAC_AUDIO, PRI_WARNING,
                "MpidWinMM::getWinNameForDevice: "
                "Failed to get IMMDevice resu;t: %d",
                result);
        }
    }
    else
    {
        OsSysLog::add(FAC_AUDIO, PRI_WARNING,
            "MpidWinMM::getWinNameForDevice: "
            "Failed to get IMMDeviceEnumerator");
    }
}

// static
bool MpidWinMM::getEndpointDataFlow(IMMDeviceEnumerator* deviceEnumeratorPtr,
                                    LPCWSTR deviceId,
                                    MpAudioEndpointFlow& flow)
{
    flow = MP_FLOW_UNKNOWN;
    if (!deviceEnumeratorPtr || !deviceId)
    {
        OsSysLog::add(FAC_AUDIO, PRI_WARNING,
            "MpidWinMM::getEndpointDataFlow: NULL enumerator or deviceId");
        return false;
    }

    IMMDevice* device = NULL;
    HRESULT hr = deviceEnumeratorPtr->GetDevice(deviceId, &device);
    if (hr != S_OK || !device)
    {
        OsSysLog::add(FAC_AUDIO, PRI_WARNING,
            "MpidWinMM::getEndpointDataFlow: GetDevice failed hr=0x%08lx",
            (unsigned long)hr);
        return false;
    }

    IMMEndpoint* endpoint = NULL;
    hr = device->QueryInterface(__uuidof(IMMEndpoint), (void**)&endpoint);
    SAFE_RELEASE(device);
    if (hr != S_OK || !endpoint)
    {
        OsSysLog::add(FAC_AUDIO, PRI_WARNING,
            "MpidWinMM::getEndpointDataFlow: QueryInterface(IMMEndpoint) failed hr=0x%08lx",
            (unsigned long)hr);
        return false;
    }

    EDataFlow comFlow;
    hr = endpoint->GetDataFlow(&comFlow);
    SAFE_RELEASE(endpoint);
    if (hr != S_OK)
    {
        OsSysLog::add(FAC_AUDIO, PRI_WARNING,
            "MpidWinMM::getEndpointDataFlow: GetDataFlow failed hr=0x%08lx",
            (unsigned long)hr);
        return false;
    }

    if (comFlow == eRender)
        flow = MP_FLOW_RENDER;
    else if (comFlow == eCapture)
        flow = MP_FLOW_CAPTURE;

    return true;
}

void MpidWinMM::getEndpointStateForName(IMMDeviceEnumerator* deviceEnumeratorPtr,
                                        const UtlString& name,
                                        UtlString& stateText)
{
    stateText = "not-enumerated";
    if (!deviceEnumeratorPtr)
    {
        stateText = "no-enumerator";
        return;
    }

    IMMDeviceCollection* collection = NULL;
    HRESULT hr = deviceEnumeratorPtr->EnumAudioEndpoints(eCapture,
                     DEVICE_STATEMASK_ALL, &collection);
    if (hr != S_OK || !collection)
    {
        stateText = "enum-failed";
        return;
    }

    UINT count = 0;
    collection->GetCount(&count);
    int bestRank = 0;
    int matches = 0;
    for (UINT i = 0; i < count; i++)
    {
        IMMDevice* device = NULL;
        if (collection->Item(i, &device) != S_OK || !device)
        {
            continue;
        }
        LPWSTR id = NULL;
        if (device->GetId(&id) == S_OK && id)
        {
            UtlString friendly;
            getWinNameForDevice(deviceEnumeratorPtr, id, friendly);
            if (nameIsSame(friendly, name))
            {
                DWORD state = 0;
                device->GetState(&state);
                int rank = (state == DEVICE_STATE_ACTIVE)     ? 4
                         : (state == DEVICE_STATE_UNPLUGGED)  ? 3
                         : (state == DEVICE_STATE_DISABLED)   ? 2
                         : (state == DEVICE_STATE_NOTPRESENT) ? 1 : 0;
                if (rank > bestRank) bestRank = rank;
                matches++;
            }
            CoTaskMemFree(id);
        }
        SAFE_RELEASE(device);
    }
    SAFE_RELEASE(collection);

    if (matches == 0)
    {
        return;
    }
    stateText = (bestRank == 4) ? "ACTIVE"
              : (bestRank == 3) ? "UNPLUGGED"
              : (bestRank == 2) ? "DISABLED"
              : (bestRank == 1) ? "NOTPRESENT" : "UNKNOWN";
    if (matches > 1)
    {
        char suffix[48];
        sprintf(suffix, " (%d endpoints share the name)", matches);
        stateText.append(suffix);
    }
}

bool MpidWinMM::nameIsSame(const UtlString& a, const UtlString& b)
{
    bool nameSame = false;
    int lenA = (int)a.length();
    int lenB = (int)b.length();

    if (lenA > 1 && lenB > 1)
    {
        UtlString aNorm = a;
        UtlString bNorm = b;

        aNorm.toLower();
        bNorm.toLower();

        if (aNorm == bNorm)
        {
            nameSame = true;
        }
        else
        {
            // Allow prefix matching in either direction
            if ((aNorm.index(bNorm) == 0) || (bNorm.index(aNorm) == 0))
            {
                nameSame = true;
            }
        }
    }

    OsSysLog::add(FAC_AUDIO, PRI_DEBUG,
        "MpidWinMM::nameIsSame(\"%s\", \"%s\") %s",
        a.data(),
        b.data(),
        nameSame ? "true" : "false");

    return(nameSame);
};
