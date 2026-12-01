//  
// Copyright (C) 2007-2026 SIPez LLC.  All rights reserved.
//
// Copyright (C) 2007 SIPfoundry Inc.
// Licensed by SIPfoundry under the LGPL license.
//
// $$
///////////////////////////////////////////////////////////////////////////////

// Author: Keith Kyzivat <kkyzivat AT SIPez DOT com>

#ifndef _MpodWinMM_h_
#define _MpodWinMM_h_

// SYSTEM INCLUDES
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <malloc.h>
#include <MMSystem.h>
#include <os/OsMutex.h>
#include <os/OsCallback.h>
#include <utl/UtlSList.h>
#include <utl/UtlVoidPtr.h>

// APPLICATION INCLUDES
#include "mp/MpOutputDeviceDriver.h"

// APPLICATION INCLUDES
#include "mp/MpTypes.h"

// DEFINES
#define DEFAULT_N_OUTPUT_BUFS 32

// How long disableDevice waits for an in-flight pushFrame to return before
// declaring it stuck (fire escape). A healthy push returns in well under
// this; one blocked inside a wave call on a removed device may never return.
#define MPOD_WINMM_PUSH_DRAIN_TIMEOUT_MS 200

// How long the destructor waits for the callback thread to exit. Bounded
// like MpidWinMM's worker join, so a thread stuck in a wave call cannot
// hang teardown (sipxUnInitialize). Longer than the input join: this
// thread also runs the ticker's pushFrame. A healthy thread exits at once.
#define MPOD_WINMM_JOIN_TIMEOUT_MS 2000

//#define DONTUSE_SLIST
#if !defined(_WIN32_WINNT) || (_WIN32_WINNT < 0x0600)
#  define DONTUSE_SLIST
#endif

// MACROS
// EXTERNAL FUNCTIONS
// EXTERNAL VARIABLES
// CONSTANTS
// STRUCTS
// TYPEDEFS
// FORWARD DECLARATIONS
class OsNotification;
class MpOutputDeviceManager;
class MpMMTimer;
struct IMMNotificationClient;
struct IMMDeviceEnumerator;

/**
*  @brief Container for Microsoft Windows device specific output driver.
*
*  The MpOutputDeviceDriver is the class for the Microsoft Windows output media 
*  driver wrapper implementation.  An instance of MpodWinMM is created for
*  every physical or logical output device (e.g. speaker).  
*
*  @note If stuttering occurs from this device driver, one can tweak the 
*        LOW_WAVEBUF_LVL value in MpodWinMM.cpp, but keep in mind increasing 
*        this directly increases latency in this device driver.
*
*  @todo With the current model of operation we should use events as
*        callback mechanism in waveOutOpen, because now we use callback function
*        from whic we set event by hands. This looks like a bit of overhead,
*        while we can use events directly.
*
*  @see MpOutputDeviceDriver
*/
class MpodWinMM : public MpOutputDeviceDriver, OsCallback
{
/* //////////////////////////// PUBLIC //////////////////////////////////// */
public:

/* ============================ CREATORS ================================== */
///@name Creators
//@{

     /// Default constructor.
   explicit
   MpodWinMM(const UtlString& name,
             MpOutputDeviceManager* outputManger,
             unsigned nOutputBuffers = DEFAULT_N_OUTPUT_BUFS);
     /**<
     *
     *  @param[in] name - unique windows device driver name 
     *             (e.g. "YAMAHA AC-XG WDM Audio", etc.)
     *  @param[in] outputmanager - pounter to the output manager this 
     *             device will belong to.
     *  @param[in] nOutputBuffers - The number of frame-sized buffers to 
     *             have around for filling with data and passing to windows.
     *  @note \p nOutputBuffers does not directly determine the latency -- 
     *        this doesn't wait until all \p nOutputBuffers are full before
     *        passing on to windows, it just makes them available if we're
     *        passing frames faster than they're being output.
     */

     /// Destructor.
   ~MpodWinMM();

//@}

/* ============================ MANIPULATORS ============================== */
///@name Manipulators
//@{

     /// @copydoc MpOutputDeviceDriver::enableDevice(unsigned, unsigned, MpFrameTime)
   OsStatus enableDevice(unsigned samplesPerFrame, 
                         unsigned samplesPerSec,
                         MpFrameTime currentFrameTime,
                         OsCallback &frameTicker);

     /// @copydoc MpOutputDeviceDriver::disableDevice()
   OsStatus disableDevice();

     /// @copydoc MpOutputDeviceDriver::pushFrame(unsigned int, const MpAudioSample*, MpFrameTime)
   OsStatus pushFrame(unsigned int numSamples,
                      const MpAudioSample* samples,
                      MpFrameTime frameTime);

     /// @brief Switch to use MMTimer for Media subsystem ticks instead of output device
   OsStatus switchToMMTimer();

   /// @brief callback used by MpMMTimer when output device is not providing ticks
   virtual OsStatus signal(const intptr_t eventData);

//@}

/* ============================ ACCESSORS ================================= */
///@name Accessors
//@{

     /// @brief get the windows name of the default wave output device.
   static UtlString getDefaultDeviceName();

//@}

/* ============================ INQUIRY =================================== */
///@name Inquiry
//@{

     /// @brief Inquire if the windows device is valid
   inline UtlBoolean isDeviceValid();

   /// @brief Inquire if the device is using the fallback MMTimer
   inline UtlBoolean isUsingFallbackTimer() const;

   /// @brief Returns TRUE if enabled but wave device has been lost (fallback active).
   inline UtlBoolean isDeviceHardwareDetached() const;

   /// @brief Fallback timer ticks in the current fallback episode, 0 if none.
   inline int getFallbackTickCount() const { return mFallbackSignalCount; }

   /// @brief Frames discarded in the current fallback episode, 0 if none.
   inline int getFallbackDiscardCount() const { return mFallbackDiscardCount; }

   /// @brief Count of pushFrame calls past the isEnabled() check.
   /**
   *  Non-zero means a push may be inside a wave call or writing into
   *  mpWaveBuffers. Must be zero at every point where those buffers
   *  are freed.
   */
   inline int getPushInFlightCount() const { return (int)mPushInFlight; }

     /// @brief TRUE if the most recent disable took the fire-escape path.
   virtual UtlBoolean lastDisableEscaped() const { return mLastDisableEscaped; }

     /// @brief Unregister the device watcher; called by the manager on retire.
   virtual void prepareForRetire();

//@}

/* //////////////////////////// PROTECTED ///////////////////////////////// */
protected:

     /// @brief Zero out a wave header, so it is ready to be filled in by us.
   WAVEHDR* initWaveHeader(int n);
     /**<
     *  Initialize all the values in the wave header indicated by \p n.
     *  @param[in] n - The index into mpWaveHeaders indicating 
     *             which wave header to initialize.
     *  @returns a pointer to the wave header that was initialized.
     */

     /// @brief Adds a header/buffer to the empty header list and notifies for a new frame.
   void finalizeProcessedHeader(WAVEHDR* pWaveHdr);
     /**<
     *  This method, called from ThreadMMProc thread, adds a header/buffer
     *  to a list of empty headers so pushFrame() knows there are free buffers
     *  to fill and send to WMM, pumps silence if we are critically low, and
     *  sends a ticker notification to keep processing data.
     *
     *  @param[in] pWaveHdr - Pointer to a wave header that windows is done with.
     */

     /// @brief callback used by wave output multimedia interface
   static void CALLBACK waveOutCallbackStatic(HWAVEOUT hwo, UINT uMsg, 
                                              void* dwInstance,
                                              void* dwParam1, void* dwParam2);
     /**< 
     *  This should only be called by the windows wave output multimedia.
     */

     /// @brief Log a summary of the current fallback episode.
     /**
     *  @param context - caller name for the log line, e.g. "enableDevice".
     *  Emits nothing when no fallback episode is in progress.
     */
   void logFallbackSummary(const char* context);

protected:
     /// @brief internal method to handle final writing of audio to the output device
   OsStatus internalPushFrame(unsigned int numSamples, 
                              const MpAudioSample* samples, 
                              MpFrameTime frameTime);

protected:
   MpOutputDeviceManager* mpOutputManger; ///< output manager this device will belong to.
   OsMutex  mEmptyHdrVPtrListsMutex; ///< Mutex to serialize access to vptr and empty header lists.
   int      mWinMMDeviceId;    ///< The underlying windows Device ID (not the 
                               ///< logical Mp device ID)
   HWAVEOUT mDevHandle;        ///< The Microsoft handle for this audio input device
   MpFrameTime mCurFrameTime;  ///< The current frame time for this device.
   unsigned mNumOutBuffers;    ///< The number of buffers to supply to windows
                               ///< for audio processing.
   unsigned mWaveBufSize;      ///< The size, in bytes, of mpWaveBuffer 
                               ///< after allocation.
   WAVEHDR* mpWaveHeaders;     ///< Array of nNumInBuffers wave headers.
   LPSTR*   mpWaveBuffers;     ///< Array of nNumInBuffers wave buffers.
   UtlSList mEmptyHeaderList;  ///< List of pointers to the mpWaveHeaders that 
                               ///< are empty, waiting to be filled.
   UtlSList mUnusedVPtrList;   ///< List of unused UtlVoidPtrs.  Used ones are
                               ///< in mEmptyHeaderList.
   int      mUnderrunLength;   ///< Length of underrun, taking place now (in frames).
   DWORD    mTotSampleCount;   ///< A count of the samples coming in via pushFrame.
   IMMNotificationClient* mWinAudioDeviceChangeCallback; ///< Callback interface for audio
                               ///< device state changes.
   IMMDeviceEnumerator* mDeviceEnumeratorPtr;
   HANDLE   mCallbackThread;   ///< Handle of thread which processes WMM messages.
   HANDLE   mCallbackEvent;    ///< Event to signal that WMM message is available for processing.
   OsAtomicLightBool mExitFlag; ///< Should processing thread finish its execution?
   MpMMTimer* mpTickerTimer;   ///< Optional timer to provide media subsystem ticks when output
                               ///< device is not working properly.
   int mFallbackSignalCount;   ///< Fallback timer ticks since entering
                               ///< fallback. Zero means not counting yet.
   int mFallbackDiscardCount;  ///< Frames discarded by internalPushFrame
                               ///< since entering fallback.
   int mFallbackFramePeriodMs; ///< Frame period captured when fallback
                               ///< began. Sampled at entry because
                               ///< getFramePeriod() asserts on a zeroed
                               ///< mSamplesPerSec, and disableDevice()
                               ///< zeroes it while the timer keeps running.
   volatile LONG mPushInFlight; ///< Count of pushFrame calls that have
                               ///< passed the isEnabled() check and may
                               ///< still be inside a wave call or writing
                               ///< into mpWaveBuffers. disableDevice must
                               ///< not free those buffers while this is
                               ///< non-zero.
   UtlBoolean mLastDisableEscaped; ///< TRUE if the most recent disable
                               ///< found a push still in flight after
                               ///< MPOD_WINMM_PUSH_DRAIN_TIMEOUT_MS. The
                               ///< callback thread is stuck in a wave call;
                               ///< the driver refuses re-enable, its
                               ///< destructor does not wait for that thread,
                               ///< and the manager retires it instead of
                               ///< deleting it.
   DWORD mEscapeTick;          ///< GetTickCount at the fire escape.
   UtlBoolean mWaveMemoryInWindows; ///< TRUE from a successful waveOutOpen
                               ///< until waveOutClose on that handle
                               ///< succeeds. While TRUE, Windows may still
                               ///< hold mpWaveHeaders and the buffers they
                               ///< point to (a handle dropped on an error
                               ///< path without a close, or a close that
                               ///< failed), so disableDevice leaks the
                               ///< buffers and replaces the header array
                               ///< instead of freeing them.

#ifndef DONTUSE_SLIST
     /// Structure used to pass WMM message data to processing thread.
   struct WinAudioDataChain
   {
      SLIST_ENTRY ItemEntry;
      UINT mCbParamMsg;
      WAVEHDR* mCbParamHdr;
   };

   SLIST_HEADER mPoolSignaled; ///< Queue of WMM messages signaled for processing.
   SLIST_HEADER mPoolFree;     ///< Pool of WMM messages.
#else
     /// Structure used to pass WMM message data to processing thread.
   class WinAudioData : public UtlVoidPtr
   {
   public:
      WinAudioData() { setValue(this); }

      UINT mCbParamMsg;
      WAVEHDR* mCbParamHdr;
   };

   UtlSList mListSignaled; ///< Queue of WMM messages signaled for processing.
   UtlSList mListFree;     ///< Pool of WMM messages.
#endif

/* //////////////////////////// PRIVATE /////////////////////////////////// */
private:

     /// Copy constructor (not implemented for this class)
   MpodWinMM(const MpodWinMM& rMpodWinMM);

     /// Assignment operator (not implemented for this class)
   MpodWinMM& operator=(const MpodWinMM& rhs);

   class MpWinOutputAudioDeviceNotifier;

     /// WMM messages processing thread.
   static DWORD WINAPI ThreadMMProc(LPVOID lpMessage);
     /**<
     *  All WMM messages are forwarded from static callback function to
     *  this thread and are actually processed here. This is done to avoid
     *  deadlocks, when other WMM functions are called from static callback
     *  functions.
     */

   OsStatus resetDevice();

     /// @brief waveOutClose and drop mDevHandle. Clears mWaveMemoryInWindows
     /// only if the close succeeded. Returns TRUE if Windows holds none of
     /// the current wave memory afterwards.
   UtlBoolean closeWaveHandle(const char* where);

     /// @brief Undo an enableDevice that failed after waveOutOpen succeeded,
     /// using disableDevice, which tears down whatever enable reached.
   void releaseFailedEnable(const char* where);

   /// @brief Walk WinMM enumeration and return the current device
   /// index for a device whose name matches mName, or -1 if no
   /// such device exists right now. Always re-queries Windows;
   /// does not consult any cached value. Used at construction
   /// (initial resolution) and at the top of every enableDevice
   /// (renumber recovery).
   int resolveDeviceIdByName();
};


/* ============================ INLINE METHODS ============================ */

UtlBoolean MpodWinMM::isDeviceValid()
{
   return mWinMMDeviceId >= 0;
}

UtlBoolean MpodWinMM::isUsingFallbackTimer() const
{
    return (mpTickerTimer != NULL);
}

inline UtlBoolean MpodWinMM::isDeviceHardwareDetached() const
{
   return isUsingFallbackTimer();
}

#endif  // _MpodWinMM_h_
