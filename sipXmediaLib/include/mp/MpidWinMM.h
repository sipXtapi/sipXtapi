//  
// Copyright (C) 2007-2026 SIPez LLC. 
// Licensed to SIPfoundry under a Contributor Agreement. 
//
// Copyright (C) 2007 SIPfoundry Inc.
// Licensed by SIPfoundry under the LGPL license.
//
// $$
///////////////////////////////////////////////////////////////////////////////

// Author: Keith Kyzivat <kkyzivat AT SIPez DOT com>

#ifndef _MpidWinMM_h_
#define _MpidWinMM_h_

// SYSTEM INCLUDES
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <MMSystem.h>

// APPLICATION INCLUDES
#include "mp/MpInputDeviceDriver.h"

// DEFINES
#define DEFAULT_N_INPUT_BUFS 32

// Bound on waiting for the worker to leave its wave call during
// disableDevice. Legitimate joins complete in single-digit ms; a
// driver that will not return (measured: never, 60 s+) trips the
// fire-escape path instead of blocking the caller forever.
#define MPID_WINMM_JOIN_TIMEOUT_MS 100

// The worker handoff requires the interlocked SLIST API (Vista+).
// No DONTUSE_SLIST fallback is provided on the input side.
#if defined(_WIN32_WINNT) && (_WIN32_WINNT < 0x0600)
#  error MpidWinMM requires _WIN32_WINNT >= 0x0600 for SLIST support
#endif

// MACROS
// EXTERNAL FUNCTIONS
// EXTERNAL VARIABLES
// CONSTANTS
// STRUCTS
// TYPEDEFS
// FORWARD DECLARATIONS
class MpInputDeviceManager;
struct IMMDeviceEnumerator;
struct IMMNotificationClient;

/**
*  @brief Container for the Microsoft Windows Multimedia specific input driver.
*
*  The MpidWinMM device driver wrapper is the concrete container containing the
*  implementation of the windows multimedia wave audio input interface.
*  This is currently driven by callbacks.
*  @see MpInputDeviceDriver
*/
class MpidWinMM : public MpInputDeviceDriver
{
    friend class MpodWinMM;
    friend class MpInputDeviceDriverTest;

/* //////////////////////////// PUBLIC //////////////////////////////////// */
public:

/* ============================ CREATORS ================================== */
///@name Creators
//@{

     /// @brief Default constructor
   MpidWinMM(const UtlString& name,
                          MpInputDeviceManager& deviceManager,
                          unsigned nInputBuffers = DEFAULT_N_INPUT_BUFS);
     /**<
     *  @param[in] name - unique device driver name
     *             (e.g. "YAMAHA AC-XG WDM Audio", etc.)
     *  @param[in] deviceManager - MpInputDeviceManager this device is to
     *             push frames to via pushFrame method
     *  @param[in] nOutputBuffers - The number of frame-sized buffers to 
     *             register with Windows to fill with frames of audio data,
     *             in case we're not fast enough to process them.
     */

     /// @brief Destructor
   virtual
   ~MpidWinMM();

//@}

/* ============================ MANIPULATORS ============================== */
///@name Manipulators
//@{

      /// @brief Initialize device driver and state
    OsStatus enableDevice(unsigned samplesPerFrame, 
                          unsigned samplesPerSec,
                          MpFrameTime currentFrameTime);
      /**<
      *  This method enables the device driver.
      *
      *  @NOTE this SHOULD NOT be used to mute/unmute a device. Disabling and
      *  enabling a device results in state and buffer queues being cleared.
      *
      *  @param[in] samplesPerFrame - the number of samples in a frame of media
      *  @param[in] samplesPerSec - sample rate for media frame in samples per second
      *  @param[in] currentFrameTime - time in milliseconds for beginning of frame
      *             relative to the MpInputDeviceManager reference time
      *  @param[in] deviceId - device Id used to identify this input device to 
      *             MpInputDeviceManager for pushFrame calls.
      */

      /// @brief Uninitialize device driver
    OsStatus disableDevice();
      /**<
      *  This method disables the device driver and should release any
      *  platform device resources so that the device might be used else where.
      *
      *  @NOTE this SHOULD NOT be used to mute/unmute a device. Disabling and
      *        enabling a device results in state and buffer queues being cleared.
      */

//@}
     
/* ============================ ACCESSORS ================================= */
///@name Accessors
//@{

     /// @brief get the windows name of the default wave input device.
   static UtlString getDefaultDeviceName();

//@}

/* ============================ INQUIRY =================================== */
///@name Inquiry
//@{

      /// @brief Inquire if the windows device is valid
    inline UtlBoolean isDeviceValid();

     /// @brief Returns TRUE if enabled but the wave device has been lost (mIsOpen FALSE).
   virtual UtlBoolean isDeviceHardwareDetached() const;

     /// @brief TRUE if the most recent disable took the fire-escape path.
   virtual UtlBoolean lastDisableEscaped() const { return mLastDisableEscaped; }

     /// @brief Unregister the device watcher; called by the manager on retire.
   virtual void prepareForRetire();

//@}

/* //////////////////////////// PROTECTED ///////////////////////////////// */
protected:

      /// @brief Zero out a wave header, so it is ready to be filled in by windows.
    WAVEHDR* initWaveHeader(int n);
      /**<
      *  Initialize all the values in the wave header indicated by <tt>n</tt>.
      *  @param[in] n - The index into <tt>mpWaveHeaders</tt> indicating 
      *             which wave header to initialize.
      *  @returns a pointer to the wave header that was initialized.
      */

      /// @brief Worker thread: all wave calls and pushFrame happen here.
    static DWORD WINAPI ThreadWMMInProc(LPVOID lpMessage);
      /**<
      *  WinMM messages are queued by waveInCallbackStatic and processed
      *  on this thread (MpodWinMM pattern). MSDN forbids wave calls from
      *  the callback context; violating that deadlocks waveInReset
      *  against a departing device.
      */

      /// @brief Worker-side handling of one completed wave header.
    void finalizeProcessedHeader(WAVEHDR* pWaveHdr);
      /**<
      *  Pushes the frame to the input device manager, then recycles the
      *  buffer with waveInAddBuffer. Discards the header untouched if
      *  the stop flag or a generation mismatch says it belongs to an
      *  ended session.
      */

      /// @brief Callback function for receiving data from windows audio.
    static void CALLBACK waveInCallbackStatic(HWAVEIN hwi,
                                              UINT uMsg,
                                              void* dwInstance,
                                              void* dwParam1,
                                              void* dwParam2);
      /**<
      *  This static method is called by the windows waveform audio functions
      *  passing incoming audio data to be processed.
      *  It queues the completed header for ThreadWMMInProc and sets the
      *  event; nothing else may run in this context (see the .cpp).
      */

    static bool nameIsSame(const UtlString& a, const UtlString& b);

     /// @brief For testing only: directly set mIsOpen to simulate hardware detach.
   void setIsOpenForTesting(UtlBoolean isOpen) { mIsOpen = isOpen; }

      // Windows device accessors
    class MpWinInputAudioDeviceNotifier;
    static IMMDeviceEnumerator* getWinDeviceEnumerator();
    static void registerDeviceEnumerator(IMMDeviceEnumerator* deviceEnumeratorPtr, IMMNotificationClient* winAudioDeviceChangeCallback);
    static void unregisterDeviceEnumerator(IMMDeviceEnumerator* deviceEnumeratorPtr, IMMNotificationClient* winAudioDeviceChangeCallback);
    static void getWinNameForDevice(IMMDeviceEnumerator* deviceEnumeratorPtr, const LPCWSTR winDeviceId, UtlString& deviceName);

    enum MpAudioEndpointFlow { MP_FLOW_UNKNOWN, MP_FLOW_RENDER, MP_FLOW_CAPTURE };
    static bool getEndpointDataFlow(IMMDeviceEnumerator* deviceEnumeratorPtr, LPCWSTR deviceId, MpAudioEndpointFlow& flow);
      /// @brief Forensic: MMDevice state of the capture endpoint(s) with this name.
    static void getEndpointStateForName(IMMDeviceEnumerator* deviceEnumeratorPtr,
                                        const UtlString& name,
                                        UtlString& stateText);
      /**
      *  Enumerates all states and matches with nameIsSame. stateText is
      *  ACTIVE / UNPLUGGED / DISABLED / NOTPRESENT / not-enumerated, with
      *  a count when several endpoints share the name (Bluetooth leaves
      *  NOTPRESENT ghosts). Logging aid only; MMDevice API, no WinMM.
      */

/* //////////////////////////// PRIVATE /////////////////////////////////// */
private:

    int mWinMMDeviceId;       ///< The underlying windows Device ID (not the
                              ///< logical Mp device ID)
    HWAVEIN mDevHandle;       ///< The Microsoft handle for this audio input device
    unsigned mNumInBuffers;   ///< The number of buffers to supply to windows
                              ///< for audio processing.
    unsigned mWaveBufSize;    ///< The size, in bytes, of mpWaveBuffer 
                              ///< after allocation.
    WAVEHDR* mpWaveHeaders;   ///< Array of nNumInBuffers wave headers.
    LPSTR* mpWaveBuffers;     ///< Array of nNumInBuffers wave buffers.
    UtlBoolean mIsOpen;       ///< Boolean indicating waveInOpen() completed.
    unsigned mnAddBufferFailures;  ///< The number of times that addBuffer called 
                              ///< within the callback has failed since last enabled.
    // ---- Worker-thread handoff (MpodWinMM pattern) ----
    // The WinMM callback only queues the completed header and sets the
    // event; the worker recycles buffers and pushes frames.

      /// Chain entry carrying one WinMM callback message to the worker.
    struct WinInAudioDataChain
    {
       SLIST_ENTRY ItemEntry;
       UINT mCbParamMsg;
       WAVEHDR* mCbParamHdr;
       LONG mGeneration;      ///< Session generation at queue time.
    };
    SLIST_HEADER mPoolSignaled; ///< Completed messages awaiting the worker.
    SLIST_HEADER mPoolFree;     ///< Free chain entries.
    HANDLE mCallbackEvent;      ///< Set by the callback when work is queued.
    HANDLE mWorkerThread;       ///< Constructor-lifetime worker thread.
    volatile LONG mWorkerExit;  ///< 1 == worker exits at next wakeup
                                ///< (destructor only).
    volatile LONG mWorkerStop;  ///< 1 == worker must make no further wave or
                                ///< manager calls. Set by disableDevice
                                ///< before the join; cleared by enableDevice.
    volatile LONG mWorkerInWaveCall; ///< 1 while the worker is inside
                                ///< waveInAddBuffer (or its failure
                                ///< close); raised before the worker
                                ///< checks mWorkerStop. disableDevice waits
                                ///< on this, not the thread handle: the
                                ///< worker is constructor-lifetime and
                                ///< must not exit per-disable.
    volatile LONG mGeneration;  ///< Incremented by each enableDevice. Queued
                                ///< work stamped with an older generation is
                                ///< discarded, so a late writer from a prior
                                ///< session can never recycle a buffer into
                                ///< the current handle.
    volatile LONG mNotPresentPosted; ///< 1 once INPUT_DEVICE_NOT_PRESENT has
                                ///< been posted for this session, by the
                                ///< worker or by the watcher; reset by
                                ///< enableDevice. Exactly one per departure.
    UtlBoolean mLastDisableEscaped; ///< TRUE if the most recent disable took
                                ///< the fire-escape path: worker join timed
                                ///< out, teardown skipped, handle and
                                ///< buffers leaked. Read by tests via
                                ///< friendship.
    DWORD mEscapeTick;          ///< GetTickCount at the fire escape.
    volatile LONG mFramesPushed;///< Frames pushed this session (worker).
    volatile LONG mStaleDiscarded;///< Queued entries dropped as stale or
                                ///< post-stop this session (worker).
    volatile LONG mWaveMemoryInWindows; ///< 1 from a successful waveInOpen
                                ///< until a successful waveInClose: Windows
                                ///< may hold the current headers and
                                ///< buffers, so they must not be freed or
                                ///< reused. Same rule as MpodWinMM.
    IMMNotificationClient* mWinAudioDeviceChangeCallback; ///< Callback interface for audio
                              ///< device state changes.
    IMMDeviceEnumerator* mDeviceEnumeratorPtr;

      /// @brief Walk WinMM enumeration and return the current device
      /// index for a device whose name matches mName, or -1 if no
      /// such device exists right now. Always re-queries Windows;
      /// does not consult any cached value. Used at construction
      /// (initial resolution) and at the top of every enableDevice
      /// (renumber recovery).
    int resolveDeviceIdByName();

      /// @brief waveInClose and drop mDevHandle. Clears mWaveMemoryInWindows
      /// only if the close succeeded. Returns TRUE if Windows holds none of
      /// the current wave memory afterwards.
    UtlBoolean closeWaveHandle(const char* where);

      /// @brief Free the wave buffers or, if Windows may still own them
      /// (mWaveMemoryInWindows), quarantine the buffers and the header
      /// array and continue on a fresh header array.
    void releaseWaveMemory(const char* where, UtlBoolean critical);

      /// @brief Undo an enableDevice that failed after waveInOpen succeeded.
      /// @param nPrepared - headers 0..nPrepared-1 were prepared.
    void releaseFailedEnable(unsigned nPrepared, const char* where);

      /// @brief Copy constructor (not implemented for this class)
    MpidWinMM(const MpInputDeviceDriver& rMpInputDeviceDriver);

      /// @brief Assignment operator (not implemented for this class)
    MpidWinMM& operator=(const MpInputDeviceDriver& rhs);
};

/* ============================ INLINE METHODS ============================ */

UtlBoolean MpidWinMM::isDeviceValid()
{
   return (mWinMMDeviceId >= 0);
}


#endif  // _MpidWinMM_h_
