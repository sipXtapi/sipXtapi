//  
// Copyright (C) 2007-2026 SIPez LLC.  All rights reserved.
//
// $$
///////////////////////////////////////////////////////////////////////////////

// Author: Alexander Chemeris <Alexander DOT Chemeris AT SIPez DOT com>

#include <os/OsIntTypes.h>
#ifdef ANDROID // [
// This fix is needed because in other case we gcc complains about struct iovec
// being redefined. This way we simply deny <linux/uio.h> from being included.
#  define __LINUX_UIO_H
#endif // ANDROID ]

#include <sipxunittests.h>
#include <sipxunit/TestUtilities.h>
#include <sipxunit/RscBracket.h>

#include <mp/MpAudioBuf.h>
#include <mp/MpSineWaveGeneratorDeviceDriver.h>
#include <os/OsTask.h>
#include <os/OsEvent.h>
#include <os/OsCallback.h>
#include <os/OsDateTime.h>
#include <utl/UtlString.h>
#include <os/OsFS.h>

#define TEST_MSEC_PER_FRAME           10  // in milliseconds
#define TEST_FRAME_RATE               (1000/TEST_MSEC_PER_FRAME) // in Hz
// This defines are for the first set of tests ONLY (Create, Enable/Disable).
#define BUFFER_NUM                    500
#define TEST_SAMPLES_PER_SECOND       8000
#define TEST_SAMPLES_PER_FRAME_SIZE   (TEST_SAMPLES_PER_SECOND/TEST_FRAME_RATE)
#define TEST_SAMPLE_DATA_SIZE         (TEST_SAMPLES_PER_SECOND*1)
#define TEST_SAMPLE_DATA_MAGNITUDE    32000
#define TEST_SAMPLE_DATA_PERIOD       (1000000/60) //in microseconds 60 Hz

#define CREATE_TEST_RUNS_NUMBER              3
#define ENABLE_DISABLE_TEST_RUNS_NUMBER      5
#define ENABLE_DISABLE_FAST_TEST_RUNS_NUMBER 10
#define TICKER_TEST_LENGTH_SEC               1
#define MEASURE_JITTER_TEST_RUNS_NUMBER      1
#define MEASURE_JITTER_TEST_LENGTH_SEC       5
// Define this to enable writing of collected jitter data to files.
//#define WRITE_JITTER_RESULTS_TO_FILE

#undef USE_TEST_DRIVER

#ifdef USE_TEST_DRIVER // USE_TEST_DRIVER [
#include <mp/MpodBufferRecorder.h>
#define OUTPUT_DRIVER MpodBufferRecorder
#define OUTPUT_DRIVER_CONSTRUCTOR_PARAMS "default", TEST_SAMPLE_DATA_SIZE*1000/TEST_SAMPLES_PER_SECOND

#elif defined(WIN32) // USE_TEST_DRIVER ][ WIN32
#include <mp/MpodWinMM.h>
#define OUTPUT_DRIVER MpodWinMM
#define OUTPUT_DRIVER_CONSTRUCTOR_PARAMS MpodWinMM::getDefaultDeviceName(), 0

#elif defined(__pingtel_on_posix__) // WIN32 ][ __pingtel_on_posix__
#  if __APPLE__
#     include <mp/MpodCoreAudio.h>
#     define OUTPUT_DRIVER MpodCoreAudio
#     define OUTPUT_DRIVER_CONSTRUCTOR_PARAMS "[default]"
#  elif defined(ANDROID)
#     include <mp/MpodAndroid.h>
#     define OUTPUT_DRIVER MpodAndroid
#     define OUTPUT_DRIVER_CONSTRUCTOR_PARAMS MpAndroidAudioBindingInterface::ENFORCED_AUDIBLE
#  else
#     include <mp/MpodOss.h>
#     define OUTPUT_DRIVER MpodOss
#     define OUTPUT_DRIVER_CONSTRUCTOR_PARAMS "/dev/dsp"
#  endif
#else // __pingtel_on_posix__ ]
#error Unknown platform!
#endif

// Test sample rates set
static int sampleRates[]={8000, 16000, 32000, 48000};
static int rateIndex;
// Sample data array
static MpAudioSample* sampleData;
static int sampleDataSz;
// Current time for callback
static int frameInCallback;
static MpFrameTime frameTime;

static void calculateSampleData(int frequency, 
                                MpAudioSample sampleData[], 
                                int sampleDataSz,
                                int samplesPerFrame,
                                int samplesPerSecond)
{
   for (int i=0; i<sampleDataSz; i++)
   {
      sampleData[i] = 
         MpSineWaveGeneratorDeviceDriver::calculateSample(0,
                                                          TEST_SAMPLE_DATA_MAGNITUDE,
                                                          1000000 / frequency,
                                                          i,
                                                          samplesPerFrame,
                                                          samplesPerSecond);
   }
}

/**
 * Unittest for MpOutputDeviceDriver
 */
class MpOutputDeviceDriverTest : public SIPX_UNIT_BASE_CLASS
{
   CPPUNIT_TEST_SUITE(MpOutputDeviceDriverTest);
   CPPUNIT_TEST(testCreate);
   CPPUNIT_TEST(testEnableDisable);
   CPPUNIT_TEST(testEnableDisableFast);
   CPPUNIT_TEST(testRscEnableDisable);
   CPPUNIT_TEST(testRscConstructDestroy);
   CPPUNIT_TEST(testTickerNotification);
   CPPUNIT_TEST(testEnableAfterSwitchToMMTimer);
   CPPUNIT_TEST(testMultipleEnableDisableCyclesAfterFallback);
   CPPUNIT_TEST(testSwitchToMMTimerWhenDisabled);
   CPPUNIT_TEST(testPushFrameDuringFallback);
   CPPUNIT_TEST(testRedundantSwitchToMMTimer);
   CPPUNIT_TEST(testFallbackTimerProducesTicks);
   CPPUNIT_TEST(testFallbackCounters);
   CPPUNIT_TEST(testReEnableAfterFallbackDisable);
   CPPUNIT_TEST(testReEnableAfterFallbackDisableProducesAudio);
   CPPUNIT_TEST(testOutputDriverWithEmptyName);
   CPPUNIT_TEST(testDestroyWhileEnabled);
   CPPUNIT_TEST(testDestroyWhileInFallback);
   CPPUNIT_TEST(testDoubleEnableOutputDevice);
   CPPUNIT_TEST(testDoubleDisableOutputDevice);
   CPPUNIT_TEST(testDisableWithoutEnable);
   CPPUNIT_TEST(measureJitter);
   CPPUNIT_TEST_SUITE_END();


public:

   void setUp()
   {
      // Create pool for data buffers
      mpPool = new MpBufPool(TEST_SAMPLES_PER_FRAME_SIZE * sizeof(MpAudioSample)
                             + MpArrayBuf::getHeaderSize(), BUFFER_NUM, "MpOutputDriverTest");
      CPPUNIT_ASSERT(mpPool != NULL);

      // Create pool for buffer headers
      mpHeadersPool = new MpBufPool(sizeof(MpAudioBuf), BUFFER_NUM, "MpOutputDriverTestHeaders");
      CPPUNIT_ASSERT(mpHeadersPool != NULL);

      // Set mpHeadersPool as default pool for audio and data pools.
      MpAudioBuf::smpDefaultPool = mpHeadersPool;
      MpDataBuf::smpDefaultPool = mpHeadersPool;
   }

   void tearDown()
   {
      if (mpPool != NULL)
      {
         delete mpPool;
      }
      if (mpHeadersPool != NULL)
      {
         delete mpHeadersPool;
      }
   }

   void testCreate()
   {
      for (int i=0; i<CREATE_TEST_RUNS_NUMBER; i++)
      {
         OUTPUT_DRIVER driver(OUTPUT_DRIVER_CONSTRUCTOR_PARAMS);

         CPPUNIT_ASSERT(!driver.isEnabled());
      }
   }

   void testEnableDisable()
   {
      CallbackUserData userData;
      OUTPUT_DRIVER driver(OUTPUT_DRIVER_CONSTRUCTOR_PARAMS);
      printf("testEnableDisable created driver: %p\n",
              &driver);
      CPPUNIT_ASSERT(!driver.isEnabled());

      userData.mDriver = &driver;
      userData.mTickTime = NULL;
      OsCallback notificationCallback((intptr_t)&userData, &driverCallback);
      sampleDataSz = 0;

      for (int i=0; i<ENABLE_DISABLE_TEST_RUNS_NUMBER; i++)
      {
         driver.enableDevice(TEST_SAMPLES_PER_FRAME_SIZE, TEST_SAMPLES_PER_SECOND,
                             0, notificationCallback);
         CPPUNIT_ASSERT(driver.isEnabled());

         OsTask::delay(50);

         driver.disableDevice();
         CPPUNIT_ASSERT(!driver.isEnabled());
      }
   }

   void testEnableDisableFast()
   {
      CallbackUserData userData;
      OUTPUT_DRIVER driver(OUTPUT_DRIVER_CONSTRUCTOR_PARAMS);
      CPPUNIT_ASSERT(!driver.isEnabled());

      userData.mDriver = &driver;
      userData.mTickTime = NULL;
      OsCallback notificationCallback((intptr_t)&userData, &driverCallback);
      sampleDataSz = 0;

      for (int i=0; i<ENABLE_DISABLE_FAST_TEST_RUNS_NUMBER; i++)
      {
         driver.enableDevice(TEST_SAMPLES_PER_FRAME_SIZE, TEST_SAMPLES_PER_SECOND,
                             0, notificationCallback);
         CPPUNIT_ASSERT(driver.isEnabled());

         driver.disableDevice();
         CPPUNIT_ASSERT(!driver.isEnabled());
      }
   }

   // Resource accounting: enable/disable cycles of the default output
   // device at two sizes. Report only (stage 1 of phase 2).
   void testRscEnableDisable()
   {
      CallbackUserData userData;
      OUTPUT_DRIVER driver(OUTPUT_DRIVER_CONSTRUCTOR_PARAMS);
      userData.mDriver = &driver;
      userData.mTickTime = NULL;
      OsCallback notificationCallback((intptr_t)&userData, &driverCallback);
      sampleDataSz = 0;

      // Warm-up cycle; also tells us whether there is a device at all.
      if (driver.enableDevice(TEST_SAMPLES_PER_FRAME_SIZE, TEST_SAMPLES_PER_SECOND,
                              0, notificationCallback) != OS_SUCCESS)
      {
         SIPX_TEST_SKIP("no output audio device to enable");
      }
      OsTask::delay(50);
      driver.disableDevice();

      const int sizes[] = {10, 20};
      for (int s = 0; s < 2; s++)
      {
         RscBracket bracket("output driver enable/disable");
         for (int i = 0; i < sizes[s]; i++)
         {
            CPPUNIT_ASSERT_EQUAL(OS_SUCCESS,
               driver.enableDevice(TEST_SAMPLES_PER_FRAME_SIZE, TEST_SAMPLES_PER_SECOND,
                                   0, notificationCallback));
            OsTask::delay(50);
            driver.disableDevice();
         }
         bracket.report(sizes[s], 200);
      }
   }

   // Resource accounting: construct and destroy output drivers (each has
   // a device watcher, a COM device enumerator, a callback thread and an
   // event) at two sizes. Nothing may be left behind per driver: no
   // Windows handle, no quarantine.
   void testRscConstructDestroy()
   {
#  ifdef WIN32
      // Warm-up; also tells us whether there is a device at all.
      OUTPUT_DRIVER* pDriver = new OUTPUT_DRIVER(OUTPUT_DRIVER_CONSTRUCTOR_PARAMS);
      if (!pDriver->isDeviceValid())
      {
         delete pDriver;
         SIPX_TEST_SKIP("no valid output audio device available");
      }
      delete pDriver;

      const int sizes[] = {10, 20};
      long handleDelta[2] = {0, 0};
      long quarDelta = 0;
      for (int s = 0; s < 2; s++)
      {
         RscBracket bracket("output driver construct/destroy");
         UtlRscSnapshot before;
         for (int i = 0; i < sizes[s]; i++)
         {
            pDriver = new OUTPUT_DRIVER(OUTPUT_DRIVER_CONSTRUCTOR_PARAMS);
            delete pDriver;
         }
         bracket.report(sizes[s], 200);
         UtlRscSnapshot after;
         handleDelta[s] = after.process().handles - before.process().handles;
         quarDelta += after.live(UtlRscCount::QUARANTINED_OBJECTS)
                      - before.live(UtlRscCount::QUARANTINED_OBJECTS);
      }

      // Handles per driver from the difference of the two sizes, so a
      // one-time handle cancels out. A leak of one handle per driver
      // adds 10; allow 2 for unrelated process activity.
      char msg[256];
      snprintf(msg, sizeof(msg),
               "output driver construct/destroy leaves Windows handles: "
               "%ld after 10 drivers, %ld after 20",
               handleDelta[0], handleDelta[1]);
      CPPUNIT_ASSERT_MESSAGE(msg, handleDelta[1] - handleDelta[0] <= 2);
      CPPUNIT_ASSERT_MESSAGE("construct/destroy must not quarantine anything",
                             quarDelta == 0);
#  else
      SIPX_TEST_SKIP("MpodWinMM is Windows-only");
#  endif
   }

   void testTickerNotification()
   {
      CallbackUserData userData;
      int numRates = sizeof(sampleRates)/sizeof(int);
      int frequencies[] = {1000, 2000, 4000, 8000, 16000, 20000, 24000, 28000};
      int numFreqs = sizeof(frequencies)/sizeof(int);

      OUTPUT_DRIVER driver(OUTPUT_DRIVER_CONSTRUCTOR_PARAMS);
      CPPUNIT_ASSERT(!driver.isEnabled());

      userData.mDriver = &driver;
      userData.mTickTime = NULL;
      OsCallback notificationCallback((intptr_t)&userData, &driverCallback);

      for(rateIndex = 0; rateIndex < numRates; rateIndex++)
      {
         sampleDataSz = sampleRates[rateIndex]*TICKER_TEST_LENGTH_SEC;
         sampleData = new MpAudioSample[sampleDataSz];

         for (int i=0; i<numFreqs; i++)
         {
            printf("Frequency: %d (Hz) Sample rate: %d/sec.\n", 
               frequencies[i], sampleRates[rateIndex]);
            calculateSampleData(frequencies[i], sampleData, sampleDataSz, 
                                sampleRates[rateIndex]/TEST_FRAME_RATE, sampleRates[rateIndex]);

            frameInCallback=0;
            driver.enableDevice(sampleRates[rateIndex]/TEST_FRAME_RATE, sampleRates[rateIndex],
                                0, notificationCallback);
            CPPUNIT_ASSERT(driver.isEnabled());

            // Wait defined amount of time.
            OsTask::delay(TICKER_TEST_LENGTH_SEC*1000);

            driver.disableDevice();
            printf("Frames played: %d\n", frameInCallback);
            CPPUNIT_ASSERT(!driver.isEnabled());
            CPPUNIT_ASSERT(frameInCallback > TICKER_TEST_LENGTH_SEC*TEST_FRAME_RATE);
         }
         delete[] sampleData;
      }
   }

   void testEnableAfterSwitchToMMTimer()
   {
#  ifdef WIN32
       CallbackUserData userData;
       OUTPUT_DRIVER driver(OUTPUT_DRIVER_CONSTRUCTOR_PARAMS);
   
       if (!driver.isDeviceValid())
       {
           SIPX_TEST_SKIP("no valid output audio device available");
       }
   
       CPPUNIT_ASSERT(!driver.isEnabled());
       CPPUNIT_ASSERT(!driver.isUsingFallbackTimer());
   
       userData.mDriver = &driver;
       userData.mTickTime = NULL;
       OsCallback notificationCallback((intptr_t)&userData, &driverCallback);
       sampleDataSz = 0;
   
       // Enable the device
       CPPUNIT_ASSERT_EQUAL(OS_SUCCESS,
           driver.enableDevice(TEST_SAMPLES_PER_FRAME_SIZE, TEST_SAMPLES_PER_SECOND,
                               0, notificationCallback));
       CPPUNIT_ASSERT(driver.isEnabled());
       CPPUNIT_ASSERT(!driver.isUsingFallbackTimer());
   
       // Let it run briefly
       OsTask::delay(50);
   
       // Simulate device failure by switching to fallback timer
       CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, driver.switchToMMTimer());
       CPPUNIT_ASSERT(driver.isUsingFallbackTimer());
   
       // Let the fallback timer run briefly
       OsTask::delay(50);
   
       // Disable
       driver.disableDevice();
       CPPUNIT_ASSERT(!driver.isEnabled());
       // Timer still exists after disable (not cleaned up there)
       CPPUNIT_ASSERT(driver.isUsingFallbackTimer());
   
       // Re-enable -- this is the key test.
       // Before the fix, mpTickerTimer would survive and internalPushFrame
       // would silently discard all audio.
       CPPUNIT_ASSERT_EQUAL(OS_SUCCESS,
           driver.enableDevice(TEST_SAMPLES_PER_FRAME_SIZE, TEST_SAMPLES_PER_SECOND,
                               0, notificationCallback));
       CPPUNIT_ASSERT(driver.isEnabled());
       CPPUNIT_ASSERT(!driver.isUsingFallbackTimer());
   
       // Let it run to confirm audio is flowing
       OsTask::delay(100);
   
       // Clean up
       driver.disableDevice();
       CPPUNIT_ASSERT(!driver.isEnabled());
#  else
       SIPX_TEST_SKIP("MpodWinMM and switchToMMTimer are Windows-only");
#  endif
   }

void testMultipleEnableDisableCyclesAfterFallback()
   {
#  ifdef WIN32
      // Test #4: Verify enable->fallback->disable->enable->disable cycles
      // do not get stuck in fallback mode. Direct regression for the
      // "no audio after reconnect" bug (Change 5: mpTickerTimer leak across
      // disable/enable). Each successful enable must clear the fallback
      // timer before opening the wave device.

      CallbackUserData userData;
      OUTPUT_DRIVER driver(OUTPUT_DRIVER_CONSTRUCTOR_PARAMS);

      if (!driver.isDeviceValid())
      {
         printf("No output device available, skipping testMultipleEnableDisableCyclesAfterFallback\n");
         return;
      }

      userData.mDriver = &driver;
      userData.mTickTime = NULL;
      OsCallback notificationCallback((intptr_t)&userData, &driverCallback);
      sampleDataSz = 0;

      const int CYCLES = 5;
      for (int cycle = 0; cycle < CYCLES; cycle++)
      {
         UtlString cycleMsg;
         cycleMsg.appendFormat("cycle: %d", cycle);

         // Enable -- must clear any leftover fallback timer from the
         // previous cycle.
         CPPUNIT_ASSERT_EQUAL_MESSAGE(cycleMsg.data(), OS_SUCCESS,
            driver.enableDevice(TEST_SAMPLES_PER_FRAME_SIZE,
                                TEST_SAMPLES_PER_SECOND,
                                0, notificationCallback));
         CPPUNIT_ASSERT_MESSAGE(cycleMsg.data(), driver.isEnabled());
         CPPUNIT_ASSERT_MESSAGE(cycleMsg.data(),
                                !driver.isUsingFallbackTimer());

         OsTask::delay(50);

         // Force the fallback path. This is what would happen on a real
         // USB unplug.
         CPPUNIT_ASSERT_EQUAL_MESSAGE(cycleMsg.data(), OS_SUCCESS,
                                      driver.switchToMMTimer());
         CPPUNIT_ASSERT_MESSAGE(cycleMsg.data(),
                                driver.isUsingFallbackTimer());

         OsTask::delay(50);

         driver.disableDevice();
         CPPUNIT_ASSERT_MESSAGE(cycleMsg.data(), !driver.isEnabled());
      }

      // After the loop, prove the next enable still works cleanly with
      // no leftover fallback state.
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS,
         driver.enableDevice(TEST_SAMPLES_PER_FRAME_SIZE,
                             TEST_SAMPLES_PER_SECOND,
                             0, notificationCallback));
      CPPUNIT_ASSERT(driver.isEnabled());
      CPPUNIT_ASSERT(!driver.isUsingFallbackTimer());

      driver.disableDevice();
      CPPUNIT_ASSERT(!driver.isEnabled());
      // Every increment must be matched by a decrement. An in-flight
      // push is legitimate momentarily; one that never drains is a
      // missed decrement and would disable the buffer guard for good.
      UtlString drainMsg;
      drainMsg.appendFormat("pushInFlight failed to drain after %d cycles: %d",
                            CYCLES, driver.getPushInFlightCount());
      CPPUNIT_ASSERT_EQUAL_MESSAGE(drainMsg.data(), 0,
                                   waitForPushDrain(driver, 500));

#  else
      printf("Skipping testMultipleEnableDisableCyclesAfterFallback on non-Windows platform\n");
#  endif
   }

   void testSwitchToMMTimerWhenDisabled()
   {
#  ifdef WIN32
      // Test #5: Verify the isEnabled() guard at the top of
      // switchToMMTimer (Change 5). Calling switchToMMTimer on a disabled
      // device must not create a fallback timer and must not crash. This
      // simulates a COM callback firing during or after disableDevice.

      CallbackUserData userData;
      OUTPUT_DRIVER driver(OUTPUT_DRIVER_CONSTRUCTOR_PARAMS);

      if (!driver.isDeviceValid())
      {
         printf("No output device available, skipping testSwitchToMMTimerWhenDisabled\n");
         return;
      }

      // Case A: never enabled.
      CPPUNIT_ASSERT(!driver.isEnabled());
      CPPUNIT_ASSERT(!driver.isUsingFallbackTimer());
      // Should be a no-op. Return value is OS_SUCCESS by current contract.
      driver.switchToMMTimer();
      CPPUNIT_ASSERT(!driver.isEnabled());
      CPPUNIT_ASSERT_MESSAGE("switchToMMTimer must not create a timer when device was never enabled",
                             !driver.isUsingFallbackTimer());

      // Case B: enabled then cleanly disabled.
      userData.mDriver = &driver;
      userData.mTickTime = NULL;
      OsCallback notificationCallback((intptr_t)&userData, &driverCallback);
      sampleDataSz = 0;

      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS,
         driver.enableDevice(TEST_SAMPLES_PER_FRAME_SIZE,
                             TEST_SAMPLES_PER_SECOND,
                             0, notificationCallback));
      CPPUNIT_ASSERT(driver.isEnabled());
      OsTask::delay(50);
      driver.disableDevice();
      CPPUNIT_ASSERT(!driver.isEnabled());
      CPPUNIT_ASSERT(!driver.isUsingFallbackTimer());

      // Now the late COM-callback case.
      driver.switchToMMTimer();
      CPPUNIT_ASSERT_MESSAGE("switchToMMTimer must not create a timer after disableDevice",
                             !driver.isUsingFallbackTimer());
      CPPUNIT_ASSERT(!driver.isEnabled());

      // Case C: re-enable must still work after the spurious switchToMMTimer.
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS,
         driver.enableDevice(TEST_SAMPLES_PER_FRAME_SIZE,
                             TEST_SAMPLES_PER_SECOND,
                             0, notificationCallback));
      CPPUNIT_ASSERT(driver.isEnabled());
      CPPUNIT_ASSERT(!driver.isUsingFallbackTimer());
      driver.disableDevice();
      CPPUNIT_ASSERT(!driver.isEnabled());
#  else
      printf("Skipping testSwitchToMMTimerWhenDisabled on non-Windows platform\n");
#  endif
   }

   void testPushFrameDuringFallback()
   {
#  ifdef WIN32
      // Test #6: pushFrame must succeed and must not crash while the
      // device is in fallback mode (mDevHandle is NULL). Direct regression
      // for Change 7 (pushFrame check on mDevHandle instead of
      // mpTickerTimer) and Change 3 (mDevHandle reliably NULL after
      // failure). Verifies internalPushFrame's silent-discard path also
      // returns success so the flowgraph keeps ticking.

      CallbackUserData userData;
      OUTPUT_DRIVER driver(OUTPUT_DRIVER_CONSTRUCTOR_PARAMS);

      if (!driver.isDeviceValid())
      {
         printf("No output device available, skipping testPushFrameDuringFallback\n");
         return;
      }

      userData.mDriver = &driver;
      userData.mTickTime = NULL;
      OsCallback notificationCallback((intptr_t)&userData, &driverCallback);

      // Build a small buffer of audio data the test will push.
      const int TEST_PUSH_FRAMES = 50;
      const int samplesPerFrame = TEST_SAMPLES_PER_FRAME_SIZE;
      sampleDataSz = TEST_PUSH_FRAMES * samplesPerFrame;
      sampleData = new MpAudioSample[sampleDataSz];
      calculateSampleData(440, sampleData, sampleDataSz, samplesPerFrame,
                          TEST_SAMPLES_PER_SECOND);

      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS,
         driver.enableDevice(samplesPerFrame, TEST_SAMPLES_PER_SECOND,
                             0, notificationCallback));
      CPPUNIT_ASSERT(driver.isEnabled());
      CPPUNIT_ASSERT(!driver.isUsingFallbackTimer());

      // Force fallback mode. After this, mDevHandle should be NULL and
      // pushFrame must follow the silent-discard path.
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, driver.switchToMMTimer());
      CPPUNIT_ASSERT(driver.isUsingFallbackTimer());

      // Push frames directly from this thread (not via the callback), to
      // exercise the pushFrame path independently of the fallback timer
      // tick rate.
      MpFrameTime t = 0;
      for (int i = 0; i < TEST_PUSH_FRAMES; i++)
      {
         UtlString frameMsg;
         frameMsg.appendFormat("pushFrame iteration: %d", i);
         CPPUNIT_ASSERT_EQUAL_MESSAGE(frameMsg.data(), OS_SUCCESS,
            driver.pushFrame(samplesPerFrame,
                             sampleData + samplesPerFrame * i,
                             t));
         t += samplesPerFrame;
      }

      // Also push a zero-length frame -- another path through pushFrame.
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, driver.pushFrame(0, NULL, t));

      // Disable while in fallback mode -- must not crash even though
      // mDevHandle is NULL.
      driver.disableDevice();
      CPPUNIT_ASSERT(!driver.isEnabled());

      delete[] sampleData;
      sampleData = NULL;
      sampleDataSz = 0;
#  else
      printf("Skipping testPushFrameDuringFallback on non-Windows platform\n");
#  endif
   }

   void testRedundantSwitchToMMTimer()
   {
#  ifdef WIN32
      // Test #1: Driver-level dedupe across many redundant
      // switchToMMTimer calls. Test #10 covers N=2 at the manager
      // level. This covers N>2 and exercises the path where multiple
      // COM callbacks could fire in rapid succession (e.g. the OS
      // delivering DEVICE_STATE_NOTPRESENT plus a session disconnect
      // event for the same physical unplug).

      CallbackUserData userData;
      OUTPUT_DRIVER driver(OUTPUT_DRIVER_CONSTRUCTOR_PARAMS);

      if (!driver.isDeviceValid())
      {
         printf("No output device available, skipping testRedundantSwitchToMMTimer\n");
         return;
      }

      userData.mDriver = &driver;
      userData.mTickTime = NULL;
      OsCallback notificationCallback((intptr_t)&userData, &driverCallback);
      sampleDataSz = 0;

      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS,
         driver.enableDevice(TEST_SAMPLES_PER_FRAME_SIZE,
                             TEST_SAMPLES_PER_SECOND,
                             0, notificationCallback));
      CPPUNIT_ASSERT(driver.isEnabled());
      CPPUNIT_ASSERT(!driver.isUsingFallbackTimer());

      OsTask::delay(50);

      // First call must succeed and put us in fallback mode.
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, driver.switchToMMTimer());
      CPPUNIT_ASSERT(driver.isUsingFallbackTimer());

      // Hammer it. Each subsequent call must be a safe no-op: must
      // not crash, must leave isUsingFallbackTimer true, must not
      // mutate the timer (we cannot directly observe the pointer here,
      // but #10 verifies no duplicate notification is dispatched).
      const int REDUNDANT_CALLS = 25;
      for (int i = 0; i < REDUNDANT_CALLS; i++)
      {
         UtlString iterMsg;
         iterMsg.appendFormat("redundant call: %d", i);
         // Return value is not asserted -- the implementation may
         // return non-success on a no-op redundant call (see
         // testNotificationDispatchOnFallback in MpOutputManagerTest).
         driver.switchToMMTimer();
         CPPUNIT_ASSERT_MESSAGE(iterMsg.data(),
                                driver.isUsingFallbackTimer());
         CPPUNIT_ASSERT_MESSAGE(iterMsg.data(), driver.isEnabled());
      }

      driver.disableDevice();
      CPPUNIT_ASSERT(!driver.isEnabled());
#  else
      printf("Skipping testRedundantSwitchToMMTimer on non-Windows platform\n");
#  endif
   }

   void testFallbackTimerProducesTicks()
   {
#  ifdef WIN32
      // Test #2: Prove the fallback timer actually fires after
      // switchToMMTimer. testEnableAfterSwitchToMMTimer only verifies
      // isUsingFallbackTimer() is true; it does not verify ticks are
      // arriving. Without this test, a regression that installs the
      // timer but fails to start it would silently pass -- and the
      // flowgraph would hang (no audio, no progress) on a real USB
      // unplug.

      CallbackUserData userData;
      OUTPUT_DRIVER driver(OUTPUT_DRIVER_CONSTRUCTOR_PARAMS);

      if (!driver.isDeviceValid())
      {
         printf("No output device available, skipping testFallbackTimerProducesTicks\n");
         return;
      }

      userData.mDriver = &driver;
      userData.mTickTime = NULL;
      OsCallback notificationCallback((intptr_t)&userData, &driverCallback);
      sampleDataSz = 0;
      // rateIndex is consulted by driverCallback to compute
      // samplesPerFrame. Anchor it to the 8000 Hz entry.
      rateIndex = 0;

      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS,
         driver.enableDevice(TEST_SAMPLES_PER_FRAME_SIZE,
                             TEST_SAMPLES_PER_SECOND,
                             0, notificationCallback));
      CPPUNIT_ASSERT(driver.isEnabled());
      CPPUNIT_ASSERT(!driver.isUsingFallbackTimer());

      // Let the wave-driver path settle so we know any ticks we count
      // after switchToMMTimer come from the fallback timer, not from
      // queued WOM_DONE callbacks still in flight.
      OsTask::delay(100);
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, driver.switchToMMTimer());
      CPPUNIT_ASSERT(driver.isUsingFallbackTimer());

      // Snapshot the tick count, wait, and confirm progress.
      int ticksBefore = frameInCallback;
      const int MEASURE_MS = 500;
      OsTask::delay(MEASURE_MS);
      int ticksAfter = frameInCallback;
      int ticksObserved = ticksAfter - ticksBefore;

      // At TEST_FRAME_RATE per second, expected ticks in MEASURE_MS
      // is roughly TEST_FRAME_RATE * MEASURE_MS / 1000. We accept a
      // generous lower bound (>= 25%) to absorb scheduler jitter on
      // CI hosts. The strict check is: more than zero ticks fired.
      const int expectedTicks = (TEST_FRAME_RATE * MEASURE_MS) / 1000;
      const int minAcceptable = expectedTicks / 4;
      UtlString tickMsg;
      tickMsg.appendFormat("Fallback timer not producing ticks: "
                           "observed=%d expected~=%d minAcceptable=%d "
                           "ticksBefore=%d ticksAfter=%d",
                           ticksObserved, expectedTicks, minAcceptable,
                           ticksBefore, ticksAfter);
      CPPUNIT_ASSERT_MESSAGE(tickMsg.data(),
                             ticksObserved >= minAcceptable);
      CPPUNIT_ASSERT_MESSAGE(tickMsg.data(), ticksObserved > 0);

      driver.disableDevice();
      CPPUNIT_ASSERT(!driver.isEnabled());
#  else
      printf("Skipping testFallbackTimerProducesTicks on non-Windows platform\n");
#  endif
   }

   void testFallbackCounters()
   {
#  ifdef WIN32
      // Verify the fallback episode counters that drive the rate-limited
      // fallback logging in MpodWinMM::signal(). Asserting on the counters
      // rather than on log file contents keeps this runnable in CI.
      //
      // Covers: the tick counter advances while in fallback; the discard
      // counter tracks it (signal() drives internalPushFrame()
      // synchronously on the same thread, so divergence means the
      // flowgraph stopped producing while the timer kept ticking -- which
      // is exactly what the periodic log line exists to expose); and
      // switchToMMTimer restarts the count per episode rather than
      // accumulating across episodes.

      CallbackUserData userData;
      MpodWinMM driver(MpodWinMM::getDefaultDeviceName(), NULL);

      if (!driver.isDeviceValid())
      {
         SIPX_TEST_SKIP("no valid output audio device available");
      }

      // No callback has run yet, so nothing can be in flight.
      CPPUNIT_ASSERT_EQUAL(0, driver.getPushInFlightCount());

      userData.mDriver = &driver;
      userData.mTickTime = NULL;
      OsCallback notificationCallback((intptr_t)&userData, &driverCallback);
      sampleDataSz = 0;
      // rateIndex is consulted by driverCallback to compute
      // samplesPerFrame. Anchor it to the 8000 Hz entry.
      rateIndex = 0;

      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS,
         driver.enableDevice(TEST_SAMPLES_PER_FRAME_SIZE,
                             TEST_SAMPLES_PER_SECOND,
                             0, notificationCallback));
      CPPUNIT_ASSERT_MESSAGE("Tick counter must be zero before fallback",
                             driver.getFallbackTickCount() == 0);
      CPPUNIT_ASSERT_MESSAGE("Discard counter must be zero before fallback",
                             driver.getFallbackDiscardCount() == 0);

      // ===== Episode 1 =====
      driver.switchToMMTimer();
      CPPUNIT_ASSERT(driver.isUsingFallbackTimer());

      const int MEASURE_MS = 300;
      OsTask::delay(MEASURE_MS);

      int ticks = driver.getFallbackTickCount();
      int discards = driver.getFallbackDiscardCount();

      UtlString msg;
      msg.appendFormat("episode 1: ticks=%d discards=%d expected~=%d",
                       ticks, discards, MEASURE_MS / TEST_MSEC_PER_FRAME);

      // The fact under test is that the counter advances at a plausible
      // rate, not that it hits an exact number. Bounds are generous to
      // absorb scheduler jitter on virtualized CI hosts.
      const int expected = MEASURE_MS / TEST_MSEC_PER_FRAME;
      CPPUNIT_ASSERT_MESSAGE(msg.data(), ticks > 0);
      CPPUNIT_ASSERT_MESSAGE(msg.data(), ticks >= expected / 4);
      CPPUNIT_ASSERT_MESSAGE(msg.data(), ticks <= expected * 4);

      // The two counters must stay within a frame or two of each other.
      // NOTE: pushFrame can return OS_FAILED if a fallback tick lands
      // while the device is being disabled, in which case
      // internalPushFrame is not reached and the counts diverge. That
      // is the disable-during-fallback race, not a counter bug.
      int skew = ticks - discards;
      if (skew < 0) skew = -skew;
      CPPUNIT_ASSERT_MESSAGE(msg.data(), skew <= 2);

      // Counters survive disableDevice -- the fallback timer deliberately
      // does too -- and are reset by switchToMMTimer at the start of the
      // next episode, not at the end of this one.
      driver.disableDevice();
      CPPUNIT_ASSERT_MESSAGE("Counters must survive disableDevice",
                             driver.getFallbackTickCount() > 0);

      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS,
         driver.enableDevice(TEST_SAMPLES_PER_FRAME_SIZE,
                             TEST_SAMPLES_PER_SECOND,
                             0, notificationCallback));
      CPPUNIT_ASSERT(!driver.isUsingFallbackTimer());

      // ===== Episode 2: must restart from zero, not accumulate =====
      driver.switchToMMTimer();
      CPPUNIT_ASSERT(driver.isUsingFallbackTimer());
      OsTask::delay(50);

      int ticks2 = driver.getFallbackTickCount();
      UtlString msg2;
      msg2.appendFormat("episode 2: ticks=%d (episode 1 was %d)",
                        ticks2, ticks);
      CPPUNIT_ASSERT_MESSAGE(msg2.data(), ticks2 > 0);
      CPPUNIT_ASSERT_MESSAGE(msg2.data(), ticks2 < ticks);

      driver.disableDevice();
      CPPUNIT_ASSERT(!driver.isEnabled());
#  else
      SIPX_TEST_SKIP("MpodWinMM is Windows-only");
#  endif
   }

   void testReEnableAfterFallbackDisable()
   {
#  ifdef WIN32
      // Minimal regression test for the "no audio after reconnect"
      // customer scenario at the driver API level. Sequence:
      //   1. enable
      //   2. switchToMMTimer (force fallback)
      //   3. disable
      //   4. enable again -- MUST return OS_SUCCESS
      //
      // testEnableAfterSwitchToMMTimer covers the same path but
      // asserts on switchToMMTimer's return value. That assertion is
      // over-specified: switchToMMTimer can legitimately return
      // non-success on edge cases (e.g. when called with the timer
      // already set; see testNotificationDispatchOnFallback in
      // MpOutputManagerTest.cpp). This test deliberately ignores
      // switchToMMTimer's return so it cannot fail for that reason.
      // It tests one fact and only one fact: the second enableDevice
      // call must succeed.

      CallbackUserData userData;
      OUTPUT_DRIVER driver(OUTPUT_DRIVER_CONSTRUCTOR_PARAMS);

      if (!driver.isDeviceValid())
      {
         SIPX_TEST_SKIP("no valid output audio device available");
      }

      userData.mDriver = &driver;
      userData.mTickTime = NULL;
      OsCallback notificationCallback((intptr_t)&userData, &driverCallback);
      sampleDataSz = 0;

      // Step 1: first enable.
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS,
         driver.enableDevice(TEST_SAMPLES_PER_FRAME_SIZE,
                             TEST_SAMPLES_PER_SECOND,
                             0, notificationCallback));
      CPPUNIT_ASSERT(driver.isEnabled());
      CPPUNIT_ASSERT(!driver.isUsingFallbackTimer());

      // Step 2: force fallback. Return value not asserted by design.
      driver.switchToMMTimer();
      CPPUNIT_ASSERT_MESSAGE(
         "switchToMMTimer must transition the driver into fallback mode",
         driver.isUsingFallbackTimer());

      // Step 3: disable from fallback. Return value not asserted by
      // design (some failure modes return non-success but still
      // leave the device disabled).
      driver.disableDevice();
      CPPUNIT_ASSERT(!driver.isEnabled());

      // Step 4: re-enable. THIS IS THE KEY ASSERTION. Before the fix,
      // this returns OS_INVALID_STATE (521) because signal() cleared
      // mWinMMDeviceId during the fallback window.
      CPPUNIT_ASSERT_EQUAL_MESSAGE(
         "Re-enable after disable from fallback mode must succeed. "
         "Failure here means the customer 'no audio after reconnect' "
         "regression has returned.",
         OS_SUCCESS,
         driver.enableDevice(TEST_SAMPLES_PER_FRAME_SIZE,
                             TEST_SAMPLES_PER_SECOND,
                             0, notificationCallback));
      CPPUNIT_ASSERT(driver.isEnabled());
      CPPUNIT_ASSERT(!driver.isUsingFallbackTimer());

      // Clean up.
      driver.disableDevice();
      CPPUNIT_ASSERT(!driver.isEnabled());
#  else
      SIPX_TEST_SKIP("MpodWinMM and switchToMMTimer are Windows-only");
#  endif
   }

   void testReEnableAfterFallbackDisableProducesAudio()
   {
#  ifdef WIN32
      // Stronger version of testReEnableAfterFallbackDisable. Same
      // enable -> switchToMMTimer -> disable -> enable sequence, but
      // after the re-enable we let the wave callback drive pushFrame
      // for a window and verify the wave callback actually fires.
      //
      // testReEnableAfterFallbackDisable proves the API state machine
      // is correct (return value, isEnabled, isUsingFallbackTimer).
      // It does NOT prove the wave subsystem is genuinely producing
      // ticks after the re-enable. A regression that left the driver
      // in some half-open state where enableDevice returns success
      // but no callbacks fire would silently pass that test. This
      // one would catch it.

      CallbackUserData userData;
      OUTPUT_DRIVER driver(OUTPUT_DRIVER_CONSTRUCTOR_PARAMS);

      if (!driver.isDeviceValid())
      {
         SIPX_TEST_SKIP("no valid output audio device available");
      }

      userData.mDriver = &driver;
      userData.mTickTime = NULL;
      OsCallback notificationCallback((intptr_t)&userData, &driverCallback);

      // Build sample data so driverCallback has something real to
      // push. driverCallback indexes sampleData by frameInCallback;
      // size for several seconds of frames at the test sample rate.
      // rateIndex is consulted by driverCallback to compute
      // samplesPerFrame; anchor it to the 8000 Hz entry in
      // sampleRates[].
      rateIndex = 0;
      const int AUDIO_WINDOW_MS = 500;
      const int samplesPerFrame =
         sampleRates[rateIndex] / TEST_FRAME_RATE;
      sampleDataSz = sampleRates[rateIndex] * 2;
      sampleData = new MpAudioSample[sampleDataSz];
      calculateSampleData(440, sampleData, sampleDataSz,
                          samplesPerFrame, sampleRates[rateIndex]);

      // First enable.
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS,
         driver.enableDevice(samplesPerFrame,
                             sampleRates[rateIndex],
                             0, notificationCallback));
      CPPUNIT_ASSERT(driver.isEnabled());
      CPPUNIT_ASSERT(!driver.isUsingFallbackTimer());

      // Force fallback. Return value not asserted (see
      // testReEnableAfterFallbackDisable for the rationale).
      driver.switchToMMTimer();
      CPPUNIT_ASSERT(driver.isUsingFallbackTimer());

      // Disable from fallback. Return value not asserted.
      driver.disableDevice();
      CPPUNIT_ASSERT(!driver.isEnabled());

      // Re-enable. KEY API ASSERTION.
      CPPUNIT_ASSERT_EQUAL_MESSAGE(
         "Re-enable after disable from fallback mode must succeed",
         OS_SUCCESS,
         driver.enableDevice(samplesPerFrame,
                             sampleRates[rateIndex],
                             0, notificationCallback));
      CPPUNIT_ASSERT(driver.isEnabled());
      CPPUNIT_ASSERT_MESSAGE(
         "Re-enabled driver must be on the wave path, not fallback",
         !driver.isUsingFallbackTimer());

      // KEY AUDIO-FLOW ASSERTION. Snapshot frameInCallback, wait,
      // and confirm the wave callback fired during the window.
      // driverCallback is invoked from the wave subsystem when
      // WOM_DONE messages arrive; if the device is genuinely on the
      // wave path and consuming buffers, frameInCallback will
      // increase.
      const int beforeCount = frameInCallback;
      OsTask::delay(AUDIO_WINDOW_MS);
      const int afterCount = frameInCallback;
      const int delta = afterCount - beforeCount;

      printf("testReEnableAfterFallbackDisableProducesAudio: "
             "frameInCallback delta over %d ms: %d\n",
             AUDIO_WINDOW_MS, delta);

      // Conservative threshold: at the test sample rate and frame
      // size, the wave callback should fire many tens of times in
      // 500 ms. We assert >= 1 to keep the test robust against
      // timing jitter on slow CI hardware -- the fact being verified
      // is "the wave path is alive after re-enable," not "callback
      // rate matches some specific number."
      CPPUNIT_ASSERT_MESSAGE(
         "Wave callback must fire at least once after re-enable from "
         "fallback. Zero callbacks means the device is silently dead "
         "even though enableDevice returned success.",
         delta >= 1);

      // Clean up.
      driver.disableDevice();
      CPPUNIT_ASSERT(!driver.isEnabled());
      delete[] sampleData;
      sampleData = NULL;
      sampleDataSz = 0;
#  else
      SIPX_TEST_SKIP("MpodWinMM and switchToMMTimer are Windows-only");
#  endif
   }

   void testOutputDriverWithEmptyName()
   {
#  ifdef WIN32
      // Construct an output driver with the empty string as a device
      // name. The empty-string-means-default convention is consumed
      // at the sipXmediaAdapterLib layer (CpTopologyGraphFactoryImpl
      // resolves "" to OUTPUT_DRIVER_DEFAULT_NAME before constructing
      // the driver), so the driver should never see "" in practice.
      // This test pins down what happens if it does: empty string
      // matches no device, isDeviceValid is false.

      MpodWinMM driver("", NULL);

      CPPUNIT_ASSERT_MESSAGE(
         "Driver constructed with empty-string name must report "
         "isDeviceValid() == false (empty string matches no device).",
         !driver.isDeviceValid());

      CallbackUserData userData;
      userData.mDriver = &driver;
      userData.mTickTime = NULL;
      OsCallback notificationCallback((intptr_t)&userData, &driverCallback);

      OsStatus enableStatus = driver.enableDevice(TEST_SAMPLES_PER_FRAME_SIZE,
                                                  TEST_SAMPLES_PER_SECOND,
                                                  0, notificationCallback);
      CPPUNIT_ASSERT_EQUAL_MESSAGE(
         "enableDevice on empty-name driver must return "
         "OS_INVALID_STATE.",
         OS_INVALID_STATE, enableStatus);
#  else
      SIPX_TEST_SKIP("MpodWinMM is Windows-only");
#  endif
   }

   void testDestroyWhileEnabled()
   {
#  ifdef WIN32
      // Construct, enable, then destroy without an explicit disable.
      // The destructor's fallback path must clean up cleanly.
      // Real-world callers should always disable before destroy, but
      // the destructor has machinery for the case where they don't,
      // and that machinery should not crash, leak, or assert in
      // production builds.

      CallbackUserData userData;
      userData.mTickTime = NULL;
      OsCallback notificationCallback((intptr_t)&userData, &driverCallback);
      sampleDataSz = 0;

      {
         MpodWinMM driver(MpodWinMM::getDefaultDeviceName(), NULL);

         if (!driver.isDeviceValid())
         {
            SIPX_TEST_SKIP("no valid output audio device available");
         }

         userData.mDriver = &driver;

         CPPUNIT_ASSERT_EQUAL(OS_SUCCESS,
            driver.enableDevice(TEST_SAMPLES_PER_FRAME_SIZE,
                                TEST_SAMPLES_PER_SECOND,
                                0, notificationCallback));
         CPPUNIT_ASSERT(driver.isEnabled());

         OsTask::delay(50);

         // Driver goes out of scope here, destructor runs while
         // isEnabled() is true. Must not crash.
      }

      // If we got here, the destructor succeeded. The test passes
      // by not crashing.
#  else
      SIPX_TEST_SKIP("MpodWinMM is Windows-only");
#  endif
   }

   void testDestroyWhileInFallback()
   {
#  ifdef WIN32
      // Construct, enable, force fallback via switchToMMTimer, then
      // destroy without an explicit disable. The destructor must
      // clean up both the enabled state AND the fallback timer.

      CallbackUserData userData;
      userData.mTickTime = NULL;
      OsCallback notificationCallback((intptr_t)&userData, &driverCallback);
      sampleDataSz = 0;

      {
         MpodWinMM driver(MpodWinMM::getDefaultDeviceName(), NULL);

         if (!driver.isDeviceValid())
         {
            SIPX_TEST_SKIP("no valid output audio device available");
         }

         userData.mDriver = &driver;

         CPPUNIT_ASSERT_EQUAL(OS_SUCCESS,
            driver.enableDevice(TEST_SAMPLES_PER_FRAME_SIZE,
                                TEST_SAMPLES_PER_SECOND,
                                0, notificationCallback));
         CPPUNIT_ASSERT(driver.isEnabled());

         CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, driver.switchToMMTimer());
         CPPUNIT_ASSERT(driver.isUsingFallbackTimer());

         OsTask::delay(50);

         // Driver goes out of scope here, destructor runs while
         // both isEnabled() and isUsingFallbackTimer() are true.
         // Must not crash, must not leak the fallback timer.
      }

      // If we got here, the destructor succeeded.
#  else
      SIPX_TEST_SKIP("MpodWinMM is Windows-only");
#  endif
   }

   void testDoubleEnableOutputDevice()
   {
#  ifdef WIN32
      // Verify the output driver's "if (isEnabled()) return
      // OS_FAILED" guard. Calling enableDevice on an already-enabled
      // driver must return non-success and must not disturb the
      // enabled state.

      MpodWinMM driver(MpodWinMM::getDefaultDeviceName(), NULL);

      if (!driver.isDeviceValid())
      {
         SIPX_TEST_SKIP("no valid output audio device available");
      }

      CallbackUserData userData;
      userData.mDriver = &driver;
      userData.mTickTime = NULL;
      OsCallback notificationCallback((intptr_t)&userData, &driverCallback);
      sampleDataSz = 0;

      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS,
         driver.enableDevice(TEST_SAMPLES_PER_FRAME_SIZE,
                             TEST_SAMPLES_PER_SECOND,
                             0, notificationCallback));
      CPPUNIT_ASSERT(driver.isEnabled());

      // Second enableDevice on the already-enabled driver. Must
      // not crash, must not return OS_SUCCESS, must leave the
      // driver enabled.
      OsStatus secondStatus = driver.enableDevice(TEST_SAMPLES_PER_FRAME_SIZE,
                                                  TEST_SAMPLES_PER_SECOND,
                                                  0, notificationCallback);
      CPPUNIT_ASSERT_MESSAGE(
         "Double enableDevice must not return OS_SUCCESS.",
         secondStatus != OS_SUCCESS);
      CPPUNIT_ASSERT_MESSAGE(
         "Double enableDevice must leave the driver enabled.",
         driver.isEnabled());

      driver.disableDevice();
      CPPUNIT_ASSERT(!driver.isEnabled());
#  else
      SIPX_TEST_SKIP("MpodWinMM is Windows-only");
#  endif
   }

   void testDoubleDisableOutputDevice()
   {
#  ifdef WIN32
      // Verify disableDevice's behavior when called on an
      // already-disabled driver. Must not crash, must not return
      // OS_SUCCESS, must not transition state.

      MpodWinMM driver(MpodWinMM::getDefaultDeviceName(), NULL);

      if (!driver.isDeviceValid())
      {
         SIPX_TEST_SKIP("no valid output audio device available");
      }

      CallbackUserData userData;
      userData.mDriver = &driver;
      userData.mTickTime = NULL;
      OsCallback notificationCallback((intptr_t)&userData, &driverCallback);
      sampleDataSz = 0;

      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS,
         driver.enableDevice(TEST_SAMPLES_PER_FRAME_SIZE,
                             TEST_SAMPLES_PER_SECOND,
                             0, notificationCallback));
      CPPUNIT_ASSERT(driver.isEnabled());

      OsTask::delay(50);

      // First disable.
      driver.disableDevice();
      CPPUNIT_ASSERT(!driver.isEnabled());

      // Second disable on the already-disabled driver. Must not
      // return OS_SUCCESS and must leave the driver disabled.
      OsStatus secondStatus = driver.disableDevice();
      CPPUNIT_ASSERT_MESSAGE(
         "Double disableDevice must not return OS_SUCCESS.",
         secondStatus != OS_SUCCESS);
      CPPUNIT_ASSERT_MESSAGE(
         "Double disableDevice must leave the driver disabled.",
         !driver.isEnabled());
#  else
      SIPX_TEST_SKIP("MpodWinMM is Windows-only");
#  endif
   }

   void testDisableWithoutEnable()
   {
#  ifdef WIN32
      // disableDevice called on a never-enabled driver. Must not
      // crash, must not return OS_SUCCESS, must not transition the
      // driver into an enabled state.

      MpodWinMM driver(MpodWinMM::getDefaultDeviceName(), NULL);

      if (!driver.isDeviceValid())
      {
         SIPX_TEST_SKIP("no valid output audio device available");
      }

      CPPUNIT_ASSERT_MESSAGE(
         "Driver must not be enabled at construction.",
         !driver.isEnabled());

      OsStatus disableStatus = driver.disableDevice();
      CPPUNIT_ASSERT_MESSAGE(
         "disableDevice on never-enabled driver must not return "
         "OS_SUCCESS.",
         disableStatus != OS_SUCCESS);
      CPPUNIT_ASSERT_MESSAGE(
         "disableDevice on never-enabled driver must leave the "
         "driver in non-enabled state.",
         !driver.isEnabled());
#  else
      SIPX_TEST_SKIP("MpodWinMM is Windows-only");
#  endif
   }

   void measureJitter()
   {
      CallbackUserData userData;
      OsEvent notificationEvent;
      int numRates = sizeof(sampleRates)/sizeof(int);
      // The tone we will test with is an 'A' 440Hz sine tone.
      int testFrequency = 440;

      OUTPUT_DRIVER driver(OUTPUT_DRIVER_CONSTRUCTOR_PARAMS);
      CPPUNIT_ASSERT(!driver.isEnabled());

      userData.mDriver = &driver;
      userData.mTickTime = NULL;
      OsCallback notificationCallback((intptr_t)&userData, &driverCallback);

      for(rateIndex = 0; rateIndex < numRates; rateIndex++)
      {
         sampleDataSz = MEASURE_JITTER_TEST_LENGTH_SEC*sampleRates[rateIndex];
         const int samplesPerFrame = sampleRates[rateIndex]/TEST_FRAME_RATE;
         const int numFrames = sampleDataSz/samplesPerFrame;
         sampleData = new MpAudioSample[sampleDataSz];

         // Calculate the data for playing one tone
         calculateSampleData(testFrequency, sampleData, sampleDataSz, 
                             samplesPerFrame, sampleRates[rateIndex]);

         // Create buffers for capturing jitter data
         OsTime* jitterTimes[MEASURE_JITTER_TEST_RUNS_NUMBER];
         for(int i = 0; i< MEASURE_JITTER_TEST_RUNS_NUMBER; i++)
            jitterTimes[i] = new OsTime[numFrames];

         // Collect a number of runs of test data defined at the top of the test file.
         for (int curRunIdx=0; curRunIdx<MEASURE_JITTER_TEST_RUNS_NUMBER; curRunIdx++)
         {
            // Enable the device for each run so that we get an accurate setup/teardown
            // for enable/disable cycle captured in each test run.
            frameInCallback=0;
            userData.mTickTime = jitterTimes[curRunIdx];
            userData.mTickTimeLength = numFrames;
            driver.enableDevice(samplesPerFrame, sampleRates[rateIndex], 0, notificationCallback);
            CPPUNIT_ASSERT(driver.isEnabled());

            // Write all the data we calculated to the device.
            OsTask::delay(MEASURE_JITTER_TEST_LENGTH_SEC*1000);

            // Disable the device to complete the run -- so that we get an accurate
            // setup/teardown for enable/disable cycle captured.
            driver.disableDevice();
            CPPUNIT_ASSERT(!driver.isEnabled());
            CPPUNIT_ASSERT(frameInCallback > TICKER_TEST_LENGTH_SEC*TEST_FRAME_RATE);

            // Now we write out the jitter data we collected to a csv file
            // First we create a UtlString that contains the formatting of data to write
            // to file.
            UtlString jitterDataStr = "";
#define TMPBUFLEN 50
            char tmpBuf[TMPBUFLEN];
            int curTmpBufLen = 0;
            for(int run = 0; run<MEASURE_JITTER_TEST_RUNS_NUMBER; run++)
            {
               for(int frame=0; frame<numFrames; frame++)
               {
                  curTmpBufLen = snprintf(tmpBuf, TMPBUFLEN, "%d",
                     (int)(jitterTimes[curRunIdx][frame].cvtToMsecs()-jitterTimes[curRunIdx][0].cvtToMsecs()));
                  jitterDataStr += tmpBuf;
                  jitterDataStr += ",";
               }
               jitterDataStr += "\n";
            }
            printf(jitterDataStr.data());
#ifdef WRITE_JITTER_RESULTS_TO_FILE // [
            curTmpBufLen = snprintf(tmpBuf, TMPBUFLEN,
               "./audiodevice_out_jitter_%dHz.csv", sampleRates[rateIndex]);
            CPPUNIT_ASSERT_EQUAL(jitterDataStr.length(),
               (size_t)OsFile::openAndWrite(tmpBuf, jitterDataStr));
#endif // WRITE_JITTER_RESULTS_TO_FILE ]
         }

         // Clean up - delete each of the second arrays of the jitterTimes multidimensional array.
         for (int i = 0; i< MEASURE_JITTER_TEST_RUNS_NUMBER; i++)
            delete[] jitterTimes[i];

         delete[] sampleData;
      }
   }

protected:

   struct CallbackUserData
   {
      MpOutputDeviceDriver *mDriver;
      OsTime* mTickTime;
      int mTickTimeLength;
   };

   static void driverCallback(const intptr_t userData, const intptr_t eventData)
   {
      CallbackUserData *pData = (CallbackUserData*)userData;
      const int samplesPerFrame = sampleRates[rateIndex]/TEST_FRAME_RATE;

      // Measure tick time
      if (pData->mTickTime != NULL && frameInCallback < pData->mTickTimeLength)
      {
         OsDateTime::getCurTime(pData->mTickTime[frameInCallback]);
      }

      // Push data to the driver
      if (samplesPerFrame*frameInCallback < sampleDataSz)
      {
         CPPUNIT_ASSERT_EQUAL(OS_SUCCESS,
                              pData->mDriver->pushFrame(samplesPerFrame,
                                                        sampleData + samplesPerFrame*frameInCallback,
                                                        frameTime));
      }
      else
      {
         CPPUNIT_ASSERT_EQUAL(OS_SUCCESS,
                              pData->mDriver->pushFrame(0, NULL, frameTime));
      }
      frameInCallback++;
      frameTime += samplesPerFrame;
   }

#  ifdef WIN32
   /// Poll until no push is in flight, up to timeoutMs. Returns the
   /// final count so the caller can report it.
   static int waitForPushDrain(MpodWinMM& driver, int timeoutMs)
   {
      const int POLL_MS = 5;
      int waited = 0;
      while (driver.getPushInFlightCount() > 0 && waited < timeoutMs)
      {
         OsTask::delay(POLL_MS);
         waited += POLL_MS;
      }
      return driver.getPushInFlightCount();
   }
#  endif

   MpBufPool *mpPool;         ///< Pool for data buffers
   MpBufPool *mpHeadersPool;  ///< Pool for buffers headers
};

CPPUNIT_TEST_SUITE_REGISTRATION(MpOutputDeviceDriverTest);
