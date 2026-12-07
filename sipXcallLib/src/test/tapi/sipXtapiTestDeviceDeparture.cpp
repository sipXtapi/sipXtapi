//
// Copyright (C) 2026 SIPez LLC.  All rights reserved.
//
// $$
///////////////////////////////////////////////////////////////////////////////

// Device-departure tests at the sipXtapi layer: a real removal of the bench capture
// device, driven by scripts/bench_trigger.py, during a live call between
// two local sipXtapi instances. These are the customer's sequences at the
// customer's layer:
//
//   1. device departs mid-call, the app hangs up
//   2. device departs mid-call, the app calls sipxUnInitialize with the
//      call still up (the reported hang/crash path)
//   3. device returns, a new call must bring up media through a fresh
//      driver
//
// The two instances share one media factory, and only the called call's
// flowgraph captures from the microphone (the calling call never posts
// mic energy). So the called call is the one using the bench device, and
// it is the one each test hangs up or uninitializes. Every test checks
// that with a mic energy precondition rather than assuming it.
//
// Bench config lives outside the repo (~/.sipx_bench/bench.conf). When it
// is missing the trigger exits 2 and each bench test records one
// "BENCH SKIPPED" point, which the runner reports as a skip.

#include <sipxunittests.h>
#include "sipXtapiTest.h"
#include "EventValidator.h"
#include "callbacks.h"
#include <os/OsTask.h>
#include <os/OsDateTime.h>
#include <os/OsSysLog.h>
#include <os/OsProcess.h>
#include <utl/UtlString.h>
#include <utl/UtlRscTrace.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef WIN32
#  define BENCH_POPEN  _popen
#  define BENCH_PCLOSE _pclose
#else
#  define BENCH_POPEN  popen
#  define BENCH_PCLOSE pclose
#endif

extern SIPX_INST g_hInst;
extern SIPX_INST g_hInst2;
extern SIPX_INST g_hInst3;
extern SIPX_INST g_hInst4;

// ---------------------------------------------------------------- helpers

static unsigned long benchNowMs(void)
{
   OsTime now;
   OsDateTime::getCurTime(now);
   return (unsigned long)now.cvtToMsecs();
}

/// Run one bench_trigger action. Returns its exit code; its output line
/// (stdout and stderr) goes to outLine. Works from the runner's cwd
/// (x64/Release or the autotools test dir) and from the repo root.
static int benchTrigger(const char* action, UtlString& outLine)
{
   outLine = "";
   const char* candidates[] = {
      "scripts/bench_trigger.py",
      "../../scripts/bench_trigger.py",
      "../../../../scripts/bench_trigger.py",
      NULL
   };
   const char* script = NULL;
   for (int i = 0; candidates[i]; i++)
   {
      FILE* probe = fopen(candidates[i], "r");
      if (probe)
      {
         fclose(probe);
         script = candidates[i];
         break;
      }
   }
   if (!script)
   {
      outLine = "BENCH NOT CONFIGURED: bench_trigger.py not found from cwd";
      return 2;
   }
   char cmd[512];
   snprintf(cmd, sizeof(cmd), "sh -c \"python3 %s %s 2>&1\"", script, action);
   FILE* p = BENCH_POPEN(cmd, "r");
   if (!p)
   {
      outLine = "FAILED: could not run bench_trigger.py";
      return 1;
   }
   char line[512];
   while (fgets(line, sizeof(line), p))
   {
      outLine.append(line);
   }
   outLine.strip(UtlString::both, '\n');
   outLine.strip(UtlString::both, '\r');
   int rc = BENCH_PCLOSE(p);
#ifndef WIN32
   if (rc > 255) rc = rc >> 8;   // wait status -> exit code
#endif
   printf("bench_trigger %s -> %d: %s\n", action, rc, outLine.data());
   fflush(stdout);
   return rc;
}

/// Skip loudly unless the bench is configured and streaming. Returns
/// FALSE when the test must return. Fills match, outMatch (the output
/// device match; defaults to match), runs, offsets.
/// With mustRun (the soak) an unusable bench is a failure, not a skip.
static UtlBoolean benchGate(UtlString& match, UtlString& outMatch, int& runs, UtlString& offsets,
                            UtlBoolean mustRun = FALSE)
{
   UtlString line;
   int rc = benchTrigger("info", line);
   if (rc != 0)
   {
      if (mustRun)
      {
         printf("SOAK FAILED: bench not configured: %s\n", line.isNull() ? "bench_trigger.py not runnable" : line.data());
         fflush(stdout);
         CPPUNIT_ASSERT_MESSAGE("soak requested but the bench is not configured", 0);
         return FALSE;
      }
      printf("BENCH SKIPPED: %s\n", line.isNull() ? "bench_trigger.py not runnable" : line.data());
      printf("SIPX_TEST_SKIP: BENCH SKIPPED: bench not configured (see line above)\n");
      fflush(stdout);
      CPPUNIT_ASSERT_MESSAGE("SIPX_TEST_SKIP: BENCH SKIPPED: bench not configured", 0);
      return FALSE;
   }
   match = "";
   outMatch = "";
   runs = 3;
   offsets = "0,250,5000";
   const char* s = strstr(line.data(), " match=");
   if (s)
   {
      s += 7;
      const char* e = strchr(s, ' ');
      match.append(s, e ? (size_t)(e - s) : strlen(s));
   }
   s = strstr(line.data(), "runs=");
   if (s) runs = atoi(s + 5);
   s = strstr(line.data(), "offsets_ms=");
   if (s)
   {
      // offsets_ms is no longer the last field; stop at the next space.
      s += 11;
      const char* e = strchr(s, ' ');
      offsets = "";
      offsets.append(s, e ? (size_t)(e - s) : strlen(s));
   }
   // output_match is the last field and may contain spaces (a WinMM
   // name such as "XB13 Hand"), so it takes the rest of the line.
   s = strstr(line.data(), " output_match=");
   if (s) outMatch = s + 14;
   if (outMatch.isNull()) outMatch = match;
   CPPUNIT_ASSERT_MESSAGE("bench info gave no device match", !match.isNull());

   rc = benchTrigger("status", line);
   if (rc == 3)
   {
      benchTrigger("connect", line);
      rc = benchTrigger("status", line);
   }
   if (rc != 0)
   {
      if (mustRun)
      {
         printf("SOAK FAILED: bench device not ready: %s\n", line.data());
         fflush(stdout);
         CPPUNIT_ASSERT_MESSAGE("soak requested but the bench device is not ready", 0);
         return FALSE;
      }
      printf("BENCH SKIPPED: device not ready: %s\n", line.data());
      printf("SIPX_TEST_SKIP: BENCH SKIPPED: bench device not ready (see line above)\n");
      fflush(stdout);
      CPPUNIT_ASSERT_MESSAGE("SIPX_TEST_SKIP: BENCH SKIPPED: bench device not ready", 0);
      return FALSE;
   }
   return TRUE;
}

static int benchOffsetMs(const UtlString& offsets, int iteration)
{
   int values[16];
   int n = 0;
   const char* s = offsets.data();
   while (*s && n < 16)
   {
      values[n++] = atoi(s);
      const char* c = strchr(s, ',');
      if (!c) break;
      s = c + 1;
   }
   return n ? values[iteration % n] : 0;
}

/// Select the bench device as the calling instance's call input device,
/// by name through the public API, the way an application does.
static UtlBoolean benchSelectInputDevice(SIPX_INST hInst, const UtlString& match,
                                         UtlString& chosen)
{
   size_t numDevices = 0;
   if (sipxAudioGetNumInputDevices(hInst, numDevices) != SIPX_RESULT_SUCCESS)
   {
      return FALSE;
   }
   for (size_t i = 0; i < numDevices; i++)
   {
      const char* name = NULL;
      if (sipxAudioGetInputDevice(hInst, (int)i, name) == SIPX_RESULT_SUCCESS
          && name && strstr(name, match.data()))
      {
         chosen = name;
         return sipxAudioSetCallInputDevice(hInst, name) == SIPX_RESULT_SUCCESS;
      }
   }
   chosen = "";
   return FALSE;
}


/// Select the bench device as the call output device, by name through the
/// public API. Selecting the same name again re-enables a device left on
/// the fallback timer by a departure (setSpeakerDevice).
static UtlBoolean benchSelectOutputDevice(SIPX_INST hInst, const UtlString& match,
                                          UtlString& chosen)
{
   size_t numDevices = 0;
   if (sipxAudioGetNumOutputDevices(hInst, numDevices) != SIPX_RESULT_SUCCESS)
   {
      return FALSE;
   }
   for (size_t i = 0; i < numDevices; i++)
   {
      const char* name = NULL;
      if (sipxAudioGetOutputDevice(hInst, (int)i, name) == SIPX_RESULT_SUCCESS
          && name && strstr(name, match.data()))
      {
         chosen = name;
         return sipxAudioSetCallOutputDevice(hInst, name) == SIPX_RESULT_SUCCESS;
      }
   }
   chosen = "";
   return FALSE;
}

/// Re-create an instance exactly as setUp does. Ports can linger in
/// TIME_WAIT right after an uninitialize, so retry briefly.
static void benchRecreateInstance(SIPX_INST& hInst, int sipPort, int tlsPort,
                                  int rtpPort, const char* identity)
{
   hInst = NULL;
   for (int attempt = 0; attempt < 20 && hInst == NULL; attempt++)
   {
      sipxInitialize(&hInst, sipPort, sipPort, tlsPort, rtpPort, 32, identity, "127.0.0.1",
                     false, NULL, NULL, NULL, true, INTERNAL_SAMPLE_RATE, DEVICE_SAMPLE_RATE);
      if (hInst == NULL)
      {
         OsTask::delay(500);
      }
   }
   CPPUNIT_ASSERT_MESSAGE("could not re-create an instance after uninitialize",
                          hInst != NULL);
   if (hInst)
   {
      sipxConfigSetConnectionIdleTimeout(hInst, 7);
   }
}

/// Media events counted from the raw event stream of one instance, for
/// the bench tests and the soak. Raw counting (not EventValidator) makes
/// the counts independent of which instance a device notification is
/// delivered to (only the most recently created media interface gets it),
/// and of the validator's look-ahead.
struct SoakCounters
{
   volatile long inputNotPresent;
   volatile long micEnergy;
};

static bool SIPX_CALLING_CONVENTION soakEventCounter(SIPX_EVENT_CATEGORY category,
                                                     void* pInfo, void* pUserData)
{
   if (category == EVENT_CATEGORY_MEDIA && pInfo && pUserData)
   {
      SIPX_MEDIA_INFO* pMedia = (SIPX_MEDIA_INFO*)pInfo;
      SoakCounters* pCount = (SoakCounters*)pUserData;
      if (pMedia->event == MEDIA_INPUT_DEVICE_NOT_PRESENT)
      {
         pCount->inputNotPresent++;
      }
      else if (pMedia->event == MEDIA_MIC_ENERGY_LEVEL)
      {
         pCount->micEnergy++;
      }
   }
   return true;
}

/// Random number generator for the soak's random mode. Not rand(), for
/// two reasons:
///  - rand() has one state for the whole C runtime, and sipX calls it
///    too (SIP tags, call IDs, nonces), and on Windows OsTaskWnt calls
///    srand() each time a task starts. Every such call would shift the
///    soak's sequence, so the same seed would not give the same delays
///    twice and a failing cycle could not be replayed.
///  - rand() differs between C runtimes (MSVC and glibc give different
///    sequences, and MSVC's range is only 0-32767), so a seed from one
///    build would mean nothing on another.
/// This is xorshift32, seeded through the murmur3 32-bit finalizer. It
/// gives the same sequence on every compiler and nothing else touches it.
/// unsigned int is 32 bits on every platform sipX builds for.
class SoakRandom
{
public:
   explicit SoakRandom(unsigned int seed)
   : mState(mix(seed))
   {
      if (mState == 0)
      {
         mState = 0x6D2B79F5u;   // xorshift must not start at zero
      }
   }

   static unsigned int mix(unsigned int h)
   {
      h ^= h >> 16;
      h *= 0x85EBCA6Bu;
      h ^= h >> 13;
      h *= 0xC2B2AE35u;
      h ^= h >> 16;
      return h;
   }

   unsigned int next()
   {
      unsigned int x = mState;
      x ^= x << 13;
      x ^= x >> 17;
      x ^= x << 5;
      mState = x;
      return x;
   }

   /// Map a drawn number to lo..hi inclusive.
   static int range(unsigned int r, int lo, int hi)
   {
      return lo + (int)(r % (unsigned int)(hi - lo + 1));
   }

private:
   unsigned int mState;
};

/// Each cycle's seed comes from the master seed and the cycle number
/// only, so one cycle's plan can be replayed without running the cycles
/// before it.
static unsigned int soakCycleSeed(unsigned int masterSeed, int cycle)
{
   return SoakRandom::mix(masterSeed ^ SoakRandom::mix((unsigned int)cycle + 0x9E3779B9u));
}

/// Wait until untilMs after trigEnd, checking the departure counters
/// every 10 ms. The first time a notification is seen is recorded in
/// firstNotifMs (ms after trigEnd); it stays -1 if none is seen.
static void soakWaitUntil(unsigned long trigEnd, unsigned long untilMs,
                          const SoakCounters& a, const SoakCounters& b,
                          long& firstNotifMs)
{
   for (;;)
   {
      unsigned long now = benchNowMs();
      if (firstNotifMs < 0 && a.inputNotPresent + b.inputNotPresent > 0)
      {
         firstNotifMs = (long)(now - trigEnd);
      }
      if (now - trigEnd >= untilMs)
      {
         break;
      }
      OsTask::delay(10);
   }
}

// ---------------------------------------------------------------- tests

// Path 1: the device departs mid-call and the app hangs up. Asserts the
// departure notification reaches the application, then the normal
// hang-up sequence on both sides. Known limitation: the notification
// reaches only the most recently created media interface (the called
// instance here), so the calling-side assertion fails until dispatch is
// fixed.
// The hang-up comes from the called call: in this two-instance setup only
// its flowgraph captures from the microphone, so it is the call using the
// device, as in the customer's application. A precondition checks that.
void sipXtapiTestSuite::testDeviceDepartureThenHangup()
{
   UtlString match, outMatch, offsets, line, chosen, chosenOut;
   int runs;
   if (!benchGate(match, outMatch, runs, offsets)) return;

   for (int it = 0; it < runs; it++)
   {
      if (!benchSelectInputDevice(g_hInst, match, chosen))
      {
         CPPUNIT_ASSERT_MESSAGE("bench device not selectable as call input device", 0);
         return;
      }
      // Reselect the output every iteration so each starts from the same
      // state: after a departure the output stays on the fallback timer
      // until it is reselected (known limitation: the output device is not
      // re-enabled when it returns).
      if (!benchSelectOutputDevice(g_hInst, outMatch, chosenOut))
      {
         CPPUNIT_ASSERT_MESSAGE("bench device not selectable as call output device", 0);
         return;
      }
      int offset = benchOffsetMs(offsets, it);
      int nowait = (it % 2);
      printf("\nbench iteration %d (%s) offset %d ms, input '%s', output '%s'\n",
             it, nowait ? "in-flight" : "post-removal", offset, chosen.data(), chosenOut.data());

      SIPX_CALL hCallingCall = SIPX_CALL_NULL;
      SIPX_LINE hCallingLine = SIPX_LINE_NULL;
      SIPX_CALL hCalledCall = SIPX_CALL_NULL;
      SIPX_LINE hCalledLine = SIPX_LINE_NULL;
      SoakCounters calledCount = { 0, 0 };
      CPPUNIT_ASSERT_EQUAL(SIPX_RESULT_SUCCESS,
         sipxEventListenerAdd(g_hInst2, soakEventCounter, &calledCount));
      doCallBasicSetup(g_hInst, "sip:calling@127.0.0.1:8000", "sip:calling@127.0.0.1:8000",
                       g_hInst2, "sip:called@127.0.0.1:9100", "sip:called@127.0.0.1:9100",
                       hCallingCall, hCallingLine, hCalledCall, hCalledLine);

      EventValidator validatorCalling("departure.calling");
      EventValidator validatorCalled("departure.called");
      validatorCalling.ignoreMediaEvent(MEDIA_MIC_ENERGY_LEVEL);
      validatorCalling.ignoreMediaEvent(MEDIA_SPEAKER_ENERGY_LEVEL);
      validatorCalled.ignoreMediaEvent(MEDIA_MIC_ENERGY_LEVEL);
      validatorCalled.ignoreMediaEvent(MEDIA_SPEAKER_ENERGY_LEVEL);
      CPPUNIT_ASSERT_EQUAL(SIPX_RESULT_SUCCESS,
         sipxEventListenerAdd(g_hInst, UniversalEventValidatorCallback, &validatorCalling));
      CPPUNIT_ASSERT_EQUAL(SIPX_RESULT_SUCCESS,
         sipxEventListenerAdd(g_hInst2, UniversalEventValidatorCallback, &validatorCalled));

      // Let media run on a live stream before the departure. 2.5 s gives
      // the mic energy precondition (one event per 1000 ms) some margin.
      OsTask::delay(2500);

      // Precondition: the called call is the one using the bench device.
      // If not, this test does not exercise the customer's case.
      printf("bench iteration %d: mic energy on called call %ld\n", it, calledCount.micEnergy);
      fflush(stdout);
      if (calledCount.micEnergy <= 0)
      {
         sipxEventListenerRemove(g_hInst, UniversalEventValidatorCallback, &validatorCalling);
         sipxEventListenerRemove(g_hInst2, UniversalEventValidatorCallback, &validatorCalled);
         sipxEventListenerRemove(g_hInst2, soakEventCounter, &calledCount);
         sipxCallDestroy(hCallingCall);
         sipxCallDestroy(hCalledCall);
         CPPUNIT_ASSERT_MESSAGE("called call has no microphone energy: it is not the call using the bench device", 0);
         return;
      }

      // Always nowait: control must return before the media task fires
      // the not-present event, or the validator misses it. The offset
      // still varies how long media ran before the departure.
      CPPUNIT_ASSERT_EQUAL_MESSAGE("bench disconnect failed", 0,
                                   benchTrigger("disconnect nowait", line));

      // The contract: the application that selected the device is told it
      // is gone.
      // Known limitation: device notifications go only to the head
      // of the device manager's dispatcher list, which is the most recently
      // created media interface in the process. Here that is the called
      // instance's call (created on the incoming INVITE), so the calling
      // instance gets neither INPUT nor OUTPUT_DEVICE_NOT_PRESENT. This
      // assertion fails until dispatch is fixed. Do not relax it.
      unsigned long t0 = benchNowMs();
      bool bRC = validatorCalling.waitForMediaEvent(MEDIA_INPUT_DEVICE_NOT_PRESENT,
                    MEDIA_CAUSE_DEVICE_UNAVAILABLE, MEDIA_TYPE_AUDIO, false, 10);
      printf("bench iteration %d: INPUT_DEVICE_NOT_PRESENT %s after %lu ms\n",
             it, bRC ? "received" : "MISSING (notifications reach only the newest media interface)", benchNowMs() - t0);
      fflush(stdout);
      CPPUNIT_ASSERT_MESSAGE("known limitation, notifications reach only the newest media interface: no MEDIA_INPUT_DEVICE_NOT_PRESENT on calling instance within 10 s", bRC);
      // The same limitation applies to the output notification: it goes to
      // the called instance. Consume it here if it ever comes; do not
      // require it.
      validatorCalling.waitForMediaEvent(MEDIA_OUTPUT_DEVICE_NOT_PRESENT,
                    MEDIA_CAUSE_DEVICE_UNAVAILABLE, MEDIA_TYPE_AUDIO, false, 1);
      // Diagnostic only, not asserted: where the notifications actually
      // landed. OUTPUT on every iteration shows the output reselect at the
      // top of the iteration brought the device back from fallback.
      bool calledIn = validatorCalled.waitForMediaEvent(MEDIA_INPUT_DEVICE_NOT_PRESENT,
                    MEDIA_CAUSE_DEVICE_UNAVAILABLE, MEDIA_TYPE_AUDIO, false, 1);
      bool calledOut = validatorCalled.waitForMediaEvent(MEDIA_OUTPUT_DEVICE_NOT_PRESENT,
                    MEDIA_CAUSE_DEVICE_UNAVAILABLE, MEDIA_TYPE_AUDIO, false, 1);
      printf("bench iteration %d: on called instance: INPUT_NOT_PRESENT %s, OUTPUT_NOT_PRESENT %s\n",
             it, calledIn ? "yes" : "no", calledOut ? "yes" : "no");
      fflush(stdout);

      // One input notification per departure, wherever it lands (the
      // newest media interface gets it). Drain and count any further
      // ones still queued on either side.
      int extraIn = 0;
      while (extraIn < 64 && validatorCalled.waitForMediaEvent(MEDIA_INPUT_DEVICE_NOT_PRESENT,
                    MEDIA_CAUSE_DEVICE_UNAVAILABLE, MEDIA_TYPE_AUDIO, false, 1))
      {
         extraIn++;
      }
      while (extraIn < 64 && validatorCalling.waitForMediaEvent(MEDIA_INPUT_DEVICE_NOT_PRESENT,
                    MEDIA_CAUSE_DEVICE_UNAVAILABLE, MEDIA_TYPE_AUDIO, false, 1))
      {
         extraIn++;
      }
      int totalIn = (bRC ? 1 : 0) + (calledIn ? 1 : 0) + extraIn;
      printf("bench iteration %d: INPUT_DEVICE_NOT_PRESENT delivered %d time(s) in all\n",
             it, totalIn);
      fflush(stdout);
      CPPUNIT_ASSERT_EQUAL_MESSAGE("not exactly one MEDIA_INPUT_DEVICE_NOT_PRESENT for one departure",
                                   1, totalIn);

      OsTask::delay(offset);

      // Hang up from the called call, the one using the device; the normal
      // sequence must complete on both sides. doCallBasicSetup returns the
      // auto-answer callback's handle as hCalledCall; the called waits use
      // the global because sipxCallDestroy clears hCalledCall.
      SIPX_CALL hPeerCall = hCallingCall;
      t0 = benchNowMs();
      CPPUNIT_ASSERT_EQUAL(SIPX_RESULT_SUCCESS, sipxCallDestroy(hCalledCall));

      bRC = validatorCalled.waitForMediaEvent(MEDIA_LOCAL_STOP, MEDIA_CAUSE_NORMAL, MEDIA_TYPE_AUDIO, false);
      CPPUNIT_ASSERT_MESSAGE("called: no MEDIA_LOCAL_STOP after hang-up", bRC);
      bRC = validatorCalled.waitForMediaEvent(MEDIA_REMOTE_STOP, MEDIA_CAUSE_NORMAL, MEDIA_TYPE_AUDIO, false);
      CPPUNIT_ASSERT_MESSAGE("called: no MEDIA_REMOTE_STOP after hang-up", bRC);
      bRC = validatorCalled.waitForCallEvent(hCalledLine, g_hAutoAnswerCallbackCall,
                    CALLSTATE_DISCONNECTED, CALLSTATE_CAUSE_NORMAL, false);
      CPPUNIT_ASSERT_MESSAGE("called: no DISCONNECTED after hang-up", bRC);
      bRC = validatorCalled.waitForCallEvent(hCalledLine, g_hAutoAnswerCallbackCall,
                    CALLSTATE_DESTROYED, CALLSTATE_CAUSE_NORMAL, false);
      CPPUNIT_ASSERT_MESSAGE("called: no DESTROYED after hang-up", bRC);

      bRC = validatorCalling.waitForMediaEvent(MEDIA_LOCAL_STOP, MEDIA_CAUSE_NORMAL, MEDIA_TYPE_AUDIO, false);
      CPPUNIT_ASSERT_MESSAGE("calling: no MEDIA_LOCAL_STOP after remote hang-up", bRC);
      bRC = validatorCalling.waitForMediaEvent(MEDIA_REMOTE_STOP, MEDIA_CAUSE_NORMAL, MEDIA_TYPE_AUDIO, false);
      CPPUNIT_ASSERT_MESSAGE("calling: no MEDIA_REMOTE_STOP after remote hang-up", bRC);
      bRC = validatorCalling.waitForCallEvent(hCallingLine, hPeerCall, CALLSTATE_DISCONNECTED,
                                              CALLSTATE_CAUSE_NORMAL, false, 10);
      CPPUNIT_ASSERT_MESSAGE("calling: no DISCONNECTED after remote hang-up", bRC);
      CPPUNIT_ASSERT_EQUAL(SIPX_RESULT_SUCCESS, sipxCallDestroy(hCallingCall));
      bRC = validatorCalling.waitForCallEvent(hCallingLine, hPeerCall, CALLSTATE_DESTROYED,
                                              CALLSTATE_CAUSE_NORMAL, false, 10);
      CPPUNIT_ASSERT_MESSAGE("calling: no DESTROYED after remote hang-up", bRC);
      printf("bench iteration %d: hang-up sequence complete in %lu ms\n", it, benchNowMs() - t0);
      fflush(stdout);

      sipxEventListenerRemove(g_hInst, UniversalEventValidatorCallback, &validatorCalling);
      sipxEventListenerRemove(g_hInst2, UniversalEventValidatorCallback, &validatorCalled);
      sipxEventListenerRemove(g_hInst2, soakEventCounter, &calledCount);
      sipxLineRemove(hCallingLine);
      sipxLineRemove(hCalledLine);

      CPPUNIT_ASSERT_EQUAL_MESSAGE("bench connect failed", 0, benchTrigger("connect", line));
      // sipXtapi's device list refreshes on its own clock; give it a
      // moment after the device is back before the next select.
      OsTask::delay(1000);
   }
   OsTask::delay(TEST_DELAY);
   checkForLeaks();
}

// Path 2: the reported failure. Device departs mid-call; the app then calls
// sipxUnInitialize with the call still up. Must return, bounded, no crash.
// The instance uninitialized is the called one: in this two-instance setup
// only the called call's flowgraph captures from the microphone (the
// calling call never posts mic energy), so it is the call using the
// departing device, as in the customer's application. A precondition
// checks that every iteration. The last iteration first releases g_hInst3
// and g_hInst4, and after the departure force-uninitializes the calling
// instance (a forced uninitialize sends no BYE, so the called call stays
// up). The called instance is then the last one, and its forced
// uninitialize tears down the media factory with the device-owning call up
// and the device gone: the customer's single-instance case.
void sipXtapiTestSuite::testDeviceDepartureThenUninitialize()
{
   UtlString match, outMatch, offsets, line, chosen, chosenOut;
   int runs;
   if (!benchGate(match, outMatch, runs, offsets)) return;

   for (int it = 0; it < runs; it++)
   {
      if (!benchSelectInputDevice(g_hInst, match, chosen))
      {
         CPPUNIT_ASSERT_MESSAGE("bench device not selectable as call input device", 0);
         return;
      }
      // Reselect the output every iteration so each starts from the same
      // state: after a departure the output stays on the fallback timer
      // until it is reselected (known limitation: the output device is not
      // re-enabled when it returns).
      if (!benchSelectOutputDevice(g_hInst, outMatch, chosenOut))
      {
         CPPUNIT_ASSERT_MESSAGE("bench device not selectable as call output device", 0);
         return;
      }
      int offset = benchOffsetMs(offsets, it);
      int nowait = (it % 2);
      const bool lastIt = (it == runs - 1);
      unsigned long t0;
      unsigned long elapsed;
      SIPX_RESULT rc;

      // Last iteration: release the idle instances first, so once the
      // calling instance is gone the called one is the last in the process.
      if (lastIt)
      {
         SIPX_INST* idle[] = { &g_hInst3, &g_hInst4 };
         for (int i = 0; i < 2; i++)
         {
            rc = sipxUnInitialize(*idle[i], true);
            CPPUNIT_ASSERT_EQUAL_MESSAGE("sipxUnInitialize of an idle instance must succeed",
                                         SIPX_RESULT_SUCCESS, rc);
            *idle[i] = NULL;
         }
      }

      // Fresh line URIs every iteration: a forced uninitialize used to leave
      // the dead instance's line in the global map (fixed), where it would
      // capture the events of a later line with the same URI. Kept as a
      // guard.
      char callingUri[64];
      char calledUri[64];
      snprintf(callingUri, sizeof(callingUri), "sip:uninitcalling%d@127.0.0.1:8000", it);
      snprintf(calledUri, sizeof(calledUri), "sip:uninitcalled%d@127.0.0.1:9100", it);

      SIPX_CALL hCallingCall = SIPX_CALL_NULL;
      SIPX_LINE hCallingLine = SIPX_LINE_NULL;
      SIPX_CALL hCalledCall = SIPX_CALL_NULL;
      SIPX_LINE hCalledLine = SIPX_LINE_NULL;
      SoakCounters calledCount = { 0, 0 };
      CPPUNIT_ASSERT_EQUAL(SIPX_RESULT_SUCCESS,
         sipxEventListenerAdd(g_hInst2, soakEventCounter, &calledCount));
      doCallBasicSetup(g_hInst, callingUri, callingUri,
                       g_hInst2, calledUri, calledUri,
                       hCallingCall, hCallingLine, hCalledCall, hCalledLine);
      // 2.5 s gives the mic energy precondition (one event per 1000 ms)
      // some margin.
      OsTask::delay(2500);

      // Precondition: the call about to be uninitialized is the one using
      // the bench device. If not, this test does not exercise the
      // customer's case.
      printf("bench iteration %d: mic energy on called call %ld\n", it, calledCount.micEnergy);
      fflush(stdout);
      if (calledCount.micEnergy <= 0)
      {
         sipxEventListenerRemove(g_hInst2, soakEventCounter, &calledCount);
         sipxCallDestroy(hCallingCall);
         sipxCallDestroy(hCalledCall);
         CPPUNIT_ASSERT_MESSAGE("called call has no microphone energy: it is not the call using the bench device", 0);
         return;     }

      CPPUNIT_ASSERT_EQUAL_MESSAGE("bench disconnect failed", 0,
                                   benchTrigger(nowait ? "disconnect nowait" : "disconnect", line));
      OsTask::delay(offset);

      if (lastIt)
      {
         // The peer goes first, forced: no BYE, so the called call stays up.
         t0 = benchNowMs();
         rc = sipxUnInitialize(g_hInst, true);
         elapsed = benchNowMs() - t0;
         printf("bench iteration %d: sipxUnInitialize(calling) -> %d in %lu ms\n",
                it, (int)rc, elapsed);
         fflush(stdout);
         CPPUNIT_ASSERT_EQUAL_MESSAGE("sipxUnInitialize of the calling instance must succeed",
                                      SIPX_RESULT_SUCCESS, rc);
         CPPUNIT_ASSERT_MESSAGE("sipxUnInitialize of the calling instance not bounded",
                                elapsed < 10000);
      }

      // The customer's sequence: uninitialize the instance whose call is
      // using the departed device, with that call up. Its listeners go
      // with it.
      t0 = benchNowMs();
      rc = sipxUnInitialize(g_hInst2, true);
      elapsed = benchNowMs() - t0;
      printf("bench iteration %d (%s) offset %d ms: sipxUnInitialize(called, call up) -> %d in %lu ms%s\n",
             it, nowait ? "in-flight" : "post-removal", offset, (int)rc, elapsed,
             lastIt ? " (last instance, factory teardown)" : "");
      fflush(stdout);
      CPPUNIT_ASSERT_EQUAL_MESSAGE("sipxUnInitialize with the device-owning call up must succeed",
                                   SIPX_RESULT_SUCCESS, rc);
      CPPUNIT_ASSERT_MESSAGE("sipxUnInitialize not bounded after device departure",
                             elapsed < 10000);

      if (!lastIt)
      {
         // The calling side is still up; end it and wait for its DESTROYED
         // before the next iteration. The validator is added only now so
         // its look-ahead covers just the teardown events.
         EventValidator validatorCallingEnd("departure.calling.end");
         validatorCallingEnd.ignoreMediaEvent(MEDIA_INPUT_DEVICE_NOT_PRESENT);
         validatorCallingEnd.ignoreMediaEvent(MEDIA_OUTPUT_DEVICE_NOT_PRESENT);
         CPPUNIT_ASSERT_EQUAL(SIPX_RESULT_SUCCESS,
            sipxEventListenerAdd(g_hInst, UniversalEventValidatorCallback, &validatorCallingEnd));
         SIPX_CALL hEndedCall = hCallingCall;
         t0 = benchNowMs();
         CPPUNIT_ASSERT_EQUAL(SIPX_RESULT_SUCCESS, sipxCallDestroy(hCallingCall));
         bool bDestroyed = validatorCallingEnd.waitForCallEvent(hCallingLine, hEndedCall,
                       CALLSTATE_DESTROYED, CALLSTATE_CAUSE_NORMAL, false, 10);
         printf("bench iteration %d: calling call DESTROYED %s after %lu ms\n",
                it, bDestroyed ? "received" : "MISSING", benchNowMs() - t0);
         fflush(stdout);
         CPPUNIT_ASSERT_MESSAGE("calling: no DESTROYED within 10 s of sipxCallDestroy", bDestroyed);
         sipxEventListenerRemove(g_hInst, UniversalEventValidatorCallback, &validatorCallingEnd);
         sipxLineRemove(hCallingLine);
      }

      // Reconnect before re-creating: sipXtapi copies the device list once,
      // in sipxInitialize (known limitation), so an instance created while the
      // device is gone never sees it.
      CPPUNIT_ASSERT_EQUAL_MESSAGE("bench connect failed", 0, benchTrigger("connect", line));
      benchRecreateInstance(g_hInst2, 9100, 9101, 9050, HINST2_ADDRESS);
      if (lastIt)
      {
         benchRecreateInstance(g_hInst3, 10000, 10001, 10050, HINST3_ADDRESS);
         benchRecreateInstance(g_hInst4, 12070, 12071, 12050, HINST4_ADDRESS);
         benchRecreateInstance(g_hInst, 8000, 8001, 8050, HINST_ADDRESS);
      }
   }
   OsTask::delay(TEST_DELAY);
   checkForLeaks();
}

// Path 3: recovery. After a departure cycle the device is back; a new call
// on a freshly selected device must carry audio from it (mic energy on the
// called call), then hang up from the called call.
void sipXtapiTestSuite::testDeviceReturnRecovery()
{
   UtlString match, outMatch, offsets, line, chosen, chosenOut;
   int runs;
   if (!benchGate(match, outMatch, runs, offsets)) return;

   for (int it = 0; it < runs; it++)
   {
      CPPUNIT_ASSERT_EQUAL_MESSAGE("bench disconnect failed", 0, benchTrigger("disconnect", line));
      OsTask::delay(1000);
      CPPUNIT_ASSERT_EQUAL_MESSAGE("bench connect failed", 0, benchTrigger("connect", line));

      // Fresh selection by name after the return: the factory's path.
      if (!benchSelectInputDevice(g_hInst, match, chosen))
      {
         CPPUNIT_ASSERT_MESSAGE("bench device not re-selectable as input after return", 0);
         return;
      }
      // Reselecting the output by the same name is the app-side recovery
      // for a known limitation (output stays on the fallback timer after
      // the device returns until it is reselected).
      if (!benchSelectOutputDevice(g_hInst, outMatch, chosenOut))
      {
         CPPUNIT_ASSERT_MESSAGE("bench device not re-selectable as output after return", 0);
         return;
      }
      // The post-return call must carry audio from the returned device, not
      // just signal: the called call (the one capturing from the device)
      // must show mic energy. doCallBasic hangs up too soon for that.
      SoakCounters calledCount = { 0, 0 };
      CPPUNIT_ASSERT_EQUAL(SIPX_RESULT_SUCCESS,
         sipxEventListenerAdd(g_hInst2, soakEventCounter, &calledCount));
      SIPX_CALL hCallingCall = SIPX_CALL_NULL;
      SIPX_LINE hCallingLine = SIPX_LINE_NULL;
      SIPX_CALL hCalledCall = SIPX_CALL_NULL;
      SIPX_LINE hCalledLine = SIPX_LINE_NULL;
      unsigned long t0 = benchNowMs();
      doCallBasicSetup(g_hInst, "sip:calling@127.0.0.1:8000", "sip:calling@127.0.0.1:8000",
                       g_hInst2, "sip:called@127.0.0.1:9100", "sip:called@127.0.0.1:9100",
                       hCallingCall, hCallingLine, hCalledCall, hCalledLine);
      EventValidator validatorCalling("recovery.calling");
      EventValidator validatorCalled("recovery.called");
      CPPUNIT_ASSERT_EQUAL(SIPX_RESULT_SUCCESS,
         sipxEventListenerAdd(g_hInst, UniversalEventValidatorCallback, &validatorCalling));
      CPPUNIT_ASSERT_EQUAL(SIPX_RESULT_SUCCESS,
         sipxEventListenerAdd(g_hInst2, UniversalEventValidatorCallback, &validatorCalled));
      OsTask::delay(2500);
      long mic = calledCount.micEnergy;
      printf("bench iteration %d: post-return call up in %lu ms on '%s' / '%s', mic energy on called call %ld\n",
             it, benchNowMs() - t0, chosen.data(), chosenOut.data(), mic);
      fflush(stdout);
      CPPUNIT_ASSERT_MESSAGE("no microphone energy on the called call after the device returned", mic > 0);

      // Hang up from the called call, the one using the device.
      SIPX_CALL hOwnerCall = hCalledCall;
      SIPX_CALL hPeerCall = hCallingCall;
      CPPUNIT_ASSERT_EQUAL(SIPX_RESULT_SUCCESS, sipxCallDestroy(hCalledCall));
      CPPUNIT_ASSERT_MESSAGE("called: no DESTROYED after hang-up",
         validatorCalled.waitForCallEvent(hCalledLine, hOwnerCall,
                       CALLSTATE_DESTROYED, CALLSTATE_CAUSE_NORMAL, false, 10));
      CPPUNIT_ASSERT_MESSAGE("calling: no DISCONNECTED after remote hang-up",
         validatorCalling.waitForCallEvent(hCallingLine, hPeerCall,
                       CALLSTATE_DISCONNECTED, CALLSTATE_CAUSE_NORMAL, false, 10));
      CPPUNIT_ASSERT_EQUAL(SIPX_RESULT_SUCCESS, sipxCallDestroy(hCallingCall));
      CPPUNIT_ASSERT_MESSAGE("calling: no DESTROYED after remote hang-up",
         validatorCalling.waitForCallEvent(hCallingLine, hPeerCall,
                       CALLSTATE_DESTROYED, CALLSTATE_CAUSE_NORMAL, false, 10));
      sipxEventListenerRemove(g_hInst, UniversalEventValidatorCallback, &validatorCalling);
      sipxEventListenerRemove(g_hInst2, UniversalEventValidatorCallback, &validatorCalled);
      sipxEventListenerRemove(g_hInst2, soakEventCounter, &calledCount);
      sipxLineRemove(hCallingLine);
      sipxLineRemove(hCalledLine);
   }
   OsTask::delay(TEST_DELAY);
   checkForLeaks();
}


// ---------------------------------------------------------------- soak

/// Run scripts/bench_sample.py for this process: handle, thread and
/// memory counts, and CRIT log lines added since the previous call.
/// Returns its exit code; its output (one line, two when a new CRIT line
/// was found) goes to outLine.
static int benchSample(int pid, const char* logPath, const char* statePath,
                       UtlString& outLine)
{
   outLine = "";
   const char* candidates[] = {
      "scripts/bench_sample.py",
      "../../scripts/bench_sample.py",
      "../../../../scripts/bench_sample.py",
      NULL
   };
   const char* script = NULL;
   for (int i = 0; candidates[i]; i++)
   {
      FILE* probe = fopen(candidates[i], "r");
      if (probe)
      {
         fclose(probe);
         script = candidates[i];
         break;
      }
   }
   if (!script)
   {
      outLine = "FAILED: bench_sample.py not found from cwd";
      return 1;
   }
   char cmd[1024];
   snprintf(cmd, sizeof(cmd), "sh -c \"python3 %s %d %s %s 2>&1\"",
            script, pid, logPath, statePath);
   FILE* p = BENCH_POPEN(cmd, "r");
   if (!p)
   {
      outLine = "FAILED: could not run bench_sample.py";
      return 1;
   }
   char line[512];
   while (fgets(line, sizeof(line), p))
   {
      outLine.append(line);
   }
   outLine.strip(UtlString::both, '\n');
   outLine.strip(UtlString::both, '\r');
   int rc = BENCH_PCLOSE(p);
#ifndef WIN32
   if (rc > 255) rc = rc >> 8;   // wait status -> exit code
#endif
   return rc;
}

/// Integer value of key (e.g. " crit_new=") in a sample line, or -1.
static int benchSampleField(const UtlString& sample, const char* key)
{
   const char* s = strstr(sample.data(), key);
   return s ? atoi(s + strlen(key)) : -1;
}

// Soak: many departure/return cycles in one process, looking for what
// builds up -- leaks, damaged drivers, rare teardown races, recovery
// decay.
//
// Runs only when SIPX_SOAK_CYCLES=N is set; SIPX_SOAK_RESULTS names the
// results file (from a Cygwin shell, a Windows path: $(cygpath -w ...)).
// SIPX_SOAK_LOG overrides the sipX log the sampler watches (default
// sipXtapi.log in the test's working directory). Without
// SIPX_SOAK_CYCLES it skips; asked for but without a usable bench it
// fails.
// SIPX_SOAK_UNINIT=calling makes the uninit outcome uninitialize the
// calling instance instead of the called one (the default).
// SIPX_SOAK_NO_DEPARTURE=1 runs every cycle without the departure, as a
// control for what the departure itself adds.
//
// Random mode (SIPX_SOAK_RANDOM=1, or SIPX_SOAK_SEED set) varies the
// timing to look for races the fixed timing cannot reach. In fixed mode
// every operation runs at least 2 s after the departure was reported;
// in random mode the operation is timed from the departure trigger, so
// it can land while Windows is still removing the device.
//   SIPX_SOAK_SEED=n          master seed (decimal or 0x hex); without it
//                             one is made from the clock. Logged either
//                             way.
//   SIPX_SOAK_REPLAY_CYCLE=n  every cycle runs cycle n's plan (needs the
//                             seed). Repeats the plan, not the hardware
//                             timing around it.
// Each cycle draws, in this order, from its own seed:
//   outcome                  hang-up, uninit or idle
//   setup                    call up to departure, 2000-5000 ms
//   band                     0: 0-300 ms, 1: 300-1500 ms, 2: 1500-5000 ms
//   departure to operation   within the band, from the trigger's return
//   return gap               device back to the next step, 0-3000 ms
// The departure is always triggered without waiting for the removal.
// Every draw, planned and actual delay, and the measured trigger and
// notification times go on the cycle's line in the results file.
// Notification rule mid-call: exactly one if it arrived before the
// operation started; zero or one (recorded) if the operation came first,
// since tearing the call down first can correctly mean nothing is told;
// more than one is always a hard failure. The fixed-timing soak still
// requires exactly one within 10 s on every mid-call cycle.
//
// Each cycle rotates the outcome, and the device always returns:
//   0  hang-up:  departure mid-call, the called call hangs up
//   1  uninit:   departure mid-call, forced sipxUnInitialize of the
//               called instance with its call up (with two instances only
//               the called call's flowgraph captures from the microphone,
//               so it is the one using the departing device, as in the
//               customer's application), then a full restart: the calling
//               instance (call up) and the idle g_hInst3/4 are
//               uninitialized too, which destroys the media factory and
//               the media task, and all four are re-created. Any
//               flowgraph a forced uninitialize left behind (a leak since
//               fixed) therefore stops each cycle instead of piling up.
//   2  idle:     departure with no call up
// In fixed mode departures alternate post-removal and in-flight, and
// offsets come from bench.conf. Hard failures stop the run: a CRIT log line (escape,
// retire, stuck worker), any sipxUnInitialize failing or taking 10 s, a
// hang-up not completing within 10 s, a departure mid-call not reported
// exactly once, no microphone energy on the called call (media not
// flowing), a flowgraph still running between cycles.
// A bench trigger failure stops the run as a bench failure. Trends
// (handles, threads, memory) are read from the results file afterwards.
void sipXtapiTestSuite::testDeviceDepartureSoak()
{
   const char* cyclesEnv = getenv("SIPX_SOAK_CYCLES");
   int cycles = cyclesEnv ? atoi(cyclesEnv) : 0;
   if (cycles <= 0)
   {
      printf("SIPX_TEST_SKIP: SOAK NOT REQUESTED (set SIPX_SOAK_CYCLES=N)\n");
      fflush(stdout);
      CPPUNIT_ASSERT_MESSAGE("SIPX_TEST_SKIP: SOAK NOT REQUESTED", 0);
      return;
   }
   const char* resultsPath = getenv("SIPX_SOAK_RESULTS");
   CPPUNIT_ASSERT_MESSAGE("soak requested but SIPX_SOAK_RESULTS is not set",
                          resultsPath != NULL);
   if (!resultsPath) return;
   FILE* results = fopen(resultsPath, "w");
   CPPUNIT_ASSERT_MESSAGE("soak cannot write the SIPX_SOAK_RESULTS file", results != NULL);
   if (!results) return;
   const char* logPath = getenv("SIPX_SOAK_LOG");
   if (!logPath) logPath = "sipXtapi.log";
   const char* uninitEnv = getenv("SIPX_SOAK_UNINIT");
   const bool uninitCalled = !(uninitEnv && strcmp(uninitEnv, "calling") == 0);
   const char* noDepEnv = getenv("SIPX_SOAK_NO_DEPARTURE");
   const bool noDeparture = (noDepEnv && atoi(noDepEnv) != 0);
   int pid = (int)OsProcess::getCurrentPID();
   const char* randomEnv = getenv("SIPX_SOAK_RANDOM");
   const char* seedEnv = getenv("SIPX_SOAK_SEED");
   const char* replayEnv = getenv("SIPX_SOAK_REPLAY_CYCLE");
   const bool randomMode = (randomEnv && atoi(randomEnv) != 0) || seedEnv || replayEnv;
   const int replayCycle = replayEnv ? atoi(replayEnv) : -1;
   CPPUNIT_ASSERT_MESSAGE("SIPX_SOAK_REPLAY_CYCLE needs SIPX_SOAK_SEED",
                          !(replayEnv && !seedEnv));
   if (replayEnv && !seedEnv)
   {
      fclose(results);
      return;
   }
   unsigned int masterSeed = seedEnv
      ? (unsigned int)strtoul(seedEnv, NULL, 0)
      : (unsigned int)benchNowMs() ^ ((unsigned int)pid * 2654435761u);
   char statePath[128];
   snprintf(statePath, sizeof(statePath), "/tmp/sipx_soak_%d.state", pid);

   UtlString match, outMatch, offsets, line, chosen, chosenOut, sample;
   int runs;
   if (!benchGate(match, outMatch, runs, offsets, TRUE))
   {
      fprintf(results, "STOP before cycle 0: bench not usable (see test output)\n");
      fclose(results);
      return;
   }

   // No log level change: this build defines LOG_TO_FILE, so
   // sipxConfigSetLogLevel does nothing and every sipxInitialize forces
   // DEBUG into sipXtapi.log (about 0.9 MB a cycle). The flowgraph check
   // depends on a DEBUG line.

   int rc = benchSample(pid, logPath, statePath, sample);
   fprintf(results, "soak start: %d cycles, pid %d, input match '%s', output match '%s', log %s, uninit %s, departures %s\n",
           cycles, pid, match.data(), outMatch.data(), logPath,
           uninitCalled ? "called" : "calling", noDeparture ? "off" : "on");
   if (randomMode)
   {
      fprintf(results, "random mode: seed 0x%08x (%u)%s", masterSeed, masterSeed,
              seedEnv ? "" : " from the clock");
      if (replayCycle >= 0)
      {
         fprintf(results, ", every cycle replays cycle %d's plan", replayCycle);
      }
      fprintf(results, "\n");
   }
   fprintf(results, "baseline rc %d %s\n", rc, sample.data());
   fflush(results);
   CPPUNIT_ASSERT_EQUAL_MESSAGE("soak sampler failed at baseline", 0, rc);
   if (rc != 0)
   {
      fclose(results);
      return;
   }

   static const char* variantName[] = { "hang-up", "uninit", "idle" };
   const char* stopReason = NULL;
   UtlBoolean benchFailure = FALSE;
   int done = 0;
   unsigned long soakStart = benchNowMs();
   // Resource accounting: one RSC line per cycle (this cycle's delta) and
   // one at the end (the whole soak, per completed cycle). Report only.
   UtlRscSnapshot rscStart;
   UtlRscSnapshot rscPrev;
   // Random mode tallies for the end of the run: mid-call cycles by where
   // the notification fell (before the operation, after it, none), and by
   // band.
   static const char* bandName[] = { "0-300", "300-1500", "1500-5000" };
   int notifBefore = 0;
   int notifAfter = 0;
   int notifNone = 0;
   int bandCount[3] = { 0, 0, 0 };

   for (int cycle = 0; cycle < cycles && !stopReason; cycle++)
   {
      int variant = cycle % 3;
      int pass = cycle / 3;
      int offset = benchOffsetMs(offsets, pass);
      int nowait = pass % 2;
      unsigned long cycleStart = benchNowMs();

      // This cycle's timing plan. Fixed mode: 2.5 s of call before the
      // departure, the bench.conf offset after the notification has
      // settled, no return gap.
      int setupPlan = 2500;
      int band = -1;
      int depOpPlan = 0;
      int retGapPlan = 0;
      unsigned int planSeed = 0;
      unsigned int rVariant = 0;
      unsigned int rSetup = 0;
      unsigned int rBand = 0;
      unsigned int rDepOp = 0;
      unsigned int rRetGap = 0;
      if (randomMode)
      {
         planSeed = soakCycleSeed(masterSeed, replayCycle >= 0 ? replayCycle : cycle);
         SoakRandom rng(planSeed);
         rVariant = rng.next();
         rSetup = rng.next();
         rBand = rng.next();
         rDepOp = rng.next();
         rRetGap = rng.next();
         variant = SoakRandom::range(rVariant, 0, 2);
         setupPlan = SoakRandom::range(rSetup, 2000, 5000);
         band = SoakRandom::range(rBand, 0, 2);
         static const int bandLo[] = { 0, 300, 1500 };
         static const int bandHi[] = { 300, 1500, 5000 };
         depOpPlan = SoakRandom::range(rDepOp, bandLo[band], bandHi[band]);
         retGapPlan = SoakRandom::range(rRetGap, 0, 3000);
         offset = -1;     // not used in random mode
         nowait = 1;      // always race the removal
      }
      unsigned long setupActual = 0;
      unsigned long trigMs = 0;
      unsigned long trigEnd = 0;
      unsigned long depOpActual = 0;
      unsigned long retGapActual = 0;
      long firstNotifMs = -1;
      UtlBoolean notifBeforeOp = FALSE;
      long notif = -1;
      long micCalling = -1;
      long micCalled = -1;
      unsigned long opMs = 0;

      SoakCounters callingCount = { 0, 0 };
      SoakCounters calledCount = { 0, 0 };
      UtlBoolean callingCounting = FALSE;
      UtlBoolean calledCounting = FALSE;
      UtlBoolean departed = FALSE;
      UtlBoolean callingGone = FALSE;
      UtlBoolean calledGone = FALSE;
      UtlBoolean restarted = FALSE;

      SIPX_CALL hCallingCall = SIPX_CALL_NULL;
      SIPX_LINE hCallingLine = SIPX_LINE_NULL;
      SIPX_CALL hCalledCall = SIPX_CALL_NULL;
      SIPX_LINE hCalledLine = SIPX_LINE_NULL;
      // Fresh line URIs every cycle: a forced uninitialize used to leave
      // the dead instance's line in the global map (fixed), where it would
      // capture the events of a line with the same URI. Kept as a guard.
      char callingUri[64];
      snprintf(callingUri, sizeof(callingUri), "sip:soak%d@127.0.0.1:8000", cycle);
      char calledUri[64];
      snprintf(calledUri, sizeof(calledUri), "sip:soakcalled%d@127.0.0.1:9100", cycle);

      EventValidator validatorCalling("soak.calling");
      EventValidator validatorCalled("soak.called");
      validatorCalling.ignoreMediaEvent(MEDIA_INPUT_DEVICE_NOT_PRESENT);
      validatorCalling.ignoreMediaEvent(MEDIA_OUTPUT_DEVICE_NOT_PRESENT);
      validatorCalled.ignoreMediaEvent(MEDIA_INPUT_DEVICE_NOT_PRESENT);
      validatorCalled.ignoreMediaEvent(MEDIA_OUTPUT_DEVICE_NOT_PRESENT);
      UtlBoolean callingValidating = FALSE;
      UtlBoolean calledValidating = FALSE;

      if (!benchSelectInputDevice(g_hInst, match, chosen)
          || !benchSelectOutputDevice(g_hInst, outMatch, chosenOut))
      {
         stopReason = "bench device not selectable";
      }
      if (!stopReason)
      {
         callingCounting = (sipxEventListenerAdd(g_hInst, soakEventCounter, &callingCount)
                            == SIPX_RESULT_SUCCESS);
         calledCounting = (sipxEventListenerAdd(g_hInst2, soakEventCounter, &calledCount)
                           == SIPX_RESULT_SUCCESS);
         if (!callingCounting || !calledCounting)
         {
            stopReason = "could not add the soak event listeners";
         }
      }

      // Call up, and media flowing on it.
      if (!stopReason && variant != 2)
      {
         doCallBasicSetup(g_hInst, callingUri, callingUri,
                          g_hInst2, calledUri, calledUri,
                          hCallingCall, hCallingLine, hCalledCall, hCalledLine);
         callingValidating = (sipxEventListenerAdd(g_hInst, UniversalEventValidatorCallback,
                                                   &validatorCalling) == SIPX_RESULT_SUCCESS);
         calledValidating = (sipxEventListenerAdd(g_hInst2, UniversalEventValidatorCallback,
                                                  &validatorCalled) == SIPX_RESULT_SUCCESS);
         // At least 2 s: one mic energy event per 1000 ms, with margin.
         unsigned long t0 = benchNowMs();
         OsTask::delay(setupPlan);
         setupActual = benchNowMs() - t0;
         // Only the called call's flowgraph captures from the microphone
         // (the calling call posts speaker energy, never mic energy), so
         // media from the device shows up there.
         micCalling = callingCount.micEnergy;
         micCalled = calledCount.micEnergy;
         if (micCalled <= 0)
         {
            stopReason = "no microphone energy on the called call (media not flowing)";
         }
      }

      // Departure. Fixed mode: wait for the notification and require it
      // exactly once before the operation. Random mode, mid-call: wait
      // only the planned time from the trigger, noting whether the
      // notification has come; the rule is applied after the operation.
      if (!stopReason && !noDeparture)
      {
         unsigned long t0 = benchNowMs();
         rc = benchTrigger(nowait ? "disconnect nowait" : "disconnect", line);
         trigEnd = benchNowMs();
         trigMs = trigEnd - t0;
         if (rc != 0)
         {
            stopReason = "bench disconnect failed";
            benchFailure = TRUE;
         }
         else if (randomMode && variant != 2)
         {
            departed = TRUE;
            soakWaitUntil(trigEnd, (unsigned long)depOpPlan, callingCount, calledCount,
                          firstNotifMs);
            depOpActual = benchNowMs() - trigEnd;
            notifBeforeOp = (firstNotifMs >= 0);
         }
         else
         {
            departed = TRUE;
            // Up to 10 s for the first notification, timed by the clock.
            soakWaitUntil(trigEnd, 0, callingCount, calledCount, firstNotifMs);
            while (firstNotifMs < 0 && benchNowMs() - trigEnd < 10000)
            {
               OsTask::delay(10);
               soakWaitUntil(trigEnd, 0, callingCount, calledCount, firstNotifMs);
            }
            // Duplicates follow within milliseconds; give them time to show.
            OsTask::delay(2000);
            notif = callingCount.inputNotPresent + calledCount.inputNotPresent;
            // With no call up nothing is capturing, so the driver cannot
            // notice the departure; only the watcher can, and it reports
            // NOTPRESENT but not UNPLUGGED. Recorded, not a hard failure.
            if (variant != 2 && notif != 1)
            {
               stopReason = "departure mid-call not reported exactly once";
            }
         }
      }

      if (!stopReason && variant != 2 && !randomMode)
      {
         OsTask::delay(offset);
      }

      // Outcome: hang-up.
      if (!stopReason && variant == 0)
      {
         // Hang up from the called call, the one using the device.
         SIPX_CALL hOwnerCall = hCalledCall;
         SIPX_CALL hPeerCall = hCallingCall;
         unsigned long t0 = benchNowMs();
         bool ok = (sipxCallDestroy(hCalledCall) == SIPX_RESULT_SUCCESS);
         ok = ok && validatorCalled.waitForCallEvent(hCalledLine, hOwnerCall,
                       CALLSTATE_DESTROYED, CALLSTATE_CAUSE_NORMAL, false, 10);
         ok = ok && validatorCalling.waitForCallEvent(hCallingLine, hPeerCall,
                       CALLSTATE_DISCONNECTED, CALLSTATE_CAUSE_NORMAL, false, 10);
         ok = ok && (sipxCallDestroy(hCallingCall) == SIPX_RESULT_SUCCESS);
         ok = ok && validatorCalling.waitForCallEvent(hCallingLine, hPeerCall,
                       CALLSTATE_DESTROYED, CALLSTATE_CAUSE_NORMAL, false, 10);
         opMs = benchNowMs() - t0;
         if (!ok)
         {
            stopReason = "hang-up did not complete within 10 s per step";
         }
      }

      // Outcome: forced uninitialize with the call up, then a full restart
      // (see the comment above the test). The device owner, by default the
      // called instance, goes first; then the instance with the other call
      // up (a forced uninitialize sends no BYE, so that call is still up
      // too); then the idle g_hInst3/4. The last one destroys the media
      // factory and the media task.
      if (!stopReason && variant == 1)
      {
         SIPX_INST& hOwner = uninitCalled ? g_hInst2 : g_hInst;
         SIPX_INST& hPeer = uninitCalled ? g_hInst : g_hInst2;
         unsigned long t0 = benchNowMs();
         SIPX_RESULT urc = sipxUnInitialize(hOwner, true);
         opMs = benchNowMs() - t0;
         t0 = benchNowMs();
         SIPX_RESULT prc = sipxUnInitialize(hPeer, true);
         unsigned long peerMs = benchNowMs() - t0;
         SIPX_RESULT irc3 = sipxUnInitialize(g_hInst3, true);
         SIPX_RESULT irc4 = sipxUnInitialize(g_hInst4, true);
         g_hInst3 = NULL;
         g_hInst4 = NULL;
         restarted = TRUE;
         // Every instance and its listeners are gone.
         callingGone = TRUE;
         calledGone = TRUE;
         callingCounting = FALSE;
         calledCounting = FALSE;
         callingValidating = FALSE;
         calledValidating = FALSE;
         if (urc != SIPX_RESULT_SUCCESS)
         {
            stopReason = "sipxUnInitialize of the device owner failed";
         }
         else if (opMs >= 10000)
         {
            stopReason = "sipxUnInitialize of the device owner not bounded (10 s)";
         }
         else if (prc != SIPX_RESULT_SUCCESS || peerMs >= 10000)
         {
            stopReason = "sipxUnInitialize of the other call's instance failed or not bounded (10 s)";
         }
         else if (irc3 != SIPX_RESULT_SUCCESS || irc4 != SIPX_RESULT_SUCCESS)
         {
            stopReason = "sipxUnInitialize of an idle instance failed";
         }
      }

      // Random mode, mid-call: the notification rule, applied after the
      // operation. After a hang-up the counters are still listening, so
      // keep watching 2 s for a late notification or duplicates; after a
      // forced uninitialize the instances and their listeners are gone.
      const char* notifWhen = "-";
      if (randomMode && departed && variant != 2)
      {
         if (variant == 0 && !stopReason)
         {
            soakWaitUntil(trigEnd, (benchNowMs() - trigEnd) + 2000, callingCount, calledCount,
                          firstNotifMs);
         }
         notif = callingCount.inputNotPresent + calledCount.inputNotPresent;
         notifWhen = notifBeforeOp ? "before" : (notif > 0 ? "after" : "none");
         if (notifBeforeOp)
         {
            notifBefore++;
         }
         else if (notif > 0)
         {
            notifAfter++;
         }
         else
         {
            notifNone++;
         }
         bandCount[band]++;
         // Seen before the operation means at least one, so the only way
         // to break "exactly one" there is a duplicate.
         if (notif > 1 && !stopReason)
         {
            stopReason = "departure mid-call reported more than once";
         }
      }

      // Clean up this cycle's listeners and lines, whatever happened.
      if (callingValidating)
      {
         sipxEventListenerRemove(g_hInst, UniversalEventValidatorCallback, &validatorCalling);
      }
      if (calledValidating)
      {
         sipxEventListenerRemove(g_hInst2, UniversalEventValidatorCallback, &validatorCalled);
      }
      if (callingCounting)
      {
         sipxEventListenerRemove(g_hInst, soakEventCounter, &callingCount);
      }
      if (calledCounting)
      {
         sipxEventListenerRemove(g_hInst2, soakEventCounter, &calledCount);
      }
      if (!callingGone && hCallingLine != SIPX_LINE_NULL)
      {
         sipxLineRemove(hCallingLine);
      }
      if (!calledGone && hCalledLine != SIPX_LINE_NULL)
      {
         sipxLineRemove(hCalledLine);
      }

      // Return. Reconnect before re-creating: sipXtapi copies the device
      // list once, in sipxInitialize (known limitation).
      if (departed)
      {
         rc = benchTrigger("connect", line);
         if (rc != 0 && !stopReason)
         {
            stopReason = "bench connect failed";
            benchFailure = TRUE;
         }
         else if (rc == 0 && randomMode)
         {
            // The device is back and streaming; vary how soon the
            // instances are re-created (or the next cycle starts) while
            // Windows is still announcing its arrival.
            unsigned long t0 = benchNowMs();
            OsTask::delay(retGapPlan);
            retGapActual = benchNowMs() - t0;
         }
      }
      if (restarted)
      {
         benchRecreateInstance(g_hInst2, 9100, 9101, 9050, HINST2_ADDRESS);
         benchRecreateInstance(g_hInst3, 10000, 10001, 10050, HINST3_ADDRESS);
         benchRecreateInstance(g_hInst4, 12070, 12071, 12050, HINST4_ADDRESS);
         benchRecreateInstance(g_hInst, 8000, 8001, 8050, HINST_ADDRESS);
         if ((g_hInst == NULL || g_hInst2 == NULL || g_hInst3 == NULL || g_hInst4 == NULL)
             && !stopReason)
         {
            stopReason = "could not re-create the instances after the restart";
         }
      }

      // Sample, and look for new CRIT lines in the log.
      rc = benchSample(pid, logPath, statePath, sample);
      if (rc != 0 && !stopReason)
      {
         stopReason = "soak sampler failed";
      }
      else if (benchSampleField(sample, " crit_new=") > 0 && !stopReason)
      {
         stopReason = "CRIT line in the sipX log (escape, retire or stuck worker)";
      }
      else if (benchSampleField(sample, " flowgraphs=") > 0 && !stopReason)
      {
         stopReason = "flowgraph still running between cycles (left by an earlier cycle)";
      }

      // Random mode: everything needed to replay and read this cycle,
      // as plan/actual pairs: the cycle's seed, each number drawn and what
      // it became, the trigger's own time, and when the notification came
      // (ms after the trigger returned; -1 for none).
      char randomFields[512];
      randomFields[0] = '\0';
      if (randomMode)
      {
         snprintf(randomFields, sizeof(randomFields),
                  " seed 0x%08x r_outcome %u r_setup %u setup_ms %d/%lu r_band %u band %d(%s)"
                  " r_dep_op %u dep_op_ms %d/%lu r_ret_gap %u ret_gap_ms %d/%lu"
                  " trig_ms %lu notif_ms %ld notif_when %s",
                  planSeed, rVariant, rSetup, setupPlan, setupActual, rBand, band,
                  bandName[band], rDepOp, depOpPlan, depOpActual, rRetGap, retGapPlan,
                  retGapActual, trigMs, firstNotifMs, notifWhen);
      }
      fprintf(results, "cycle %d %s %s offset %d notif %ld mic_calling %ld mic_called %ld op_ms %lu cycle_ms %lu %s%s%s%s\n",
              cycle, variantName[variant], nowait ? "in-flight" : "post-removal", offset,
              notif, micCalling, micCalled, opMs, benchNowMs() - cycleStart, sample.data(),
              randomFields, stopReason ? " STOP: " : "", stopReason ? stopReason : "");
      {
         UtlRscSnapshot rscNow;
         char rscLabel[64];
         snprintf(rscLabel, sizeof(rscLabel), "soak cycle %d %s", cycle, variantName[variant]);
         UtlString rscLine;
         rscNow.formatDelta(rscPrev, rscLabel, rscLine);
         fprintf(results, "%s\n", rscLine.data());
         rscPrev.take();
      }
      fflush(results);
      if (randomMode)
      {
         printf("soak cycle %d %s: seed 0x%08x band %d dep_op_ms %lu notif %ld (%s) mic_called %ld op_ms %lu%s%s\n",
                cycle, variantName[variant], planSeed, band, depOpActual, notif, notifWhen,
                micCalled, opMs, stopReason ? " STOP: " : "", stopReason ? stopReason : "");
      }
      else
      {
         printf("soak cycle %d %s: notif %ld mic_called %ld op_ms %lu%s%s\n",
                cycle, variantName[variant], notif, micCalled, opMs,
                stopReason ? " STOP: " : "", stopReason ? stopReason : "");
      }
      fflush(stdout);
      if (!stopReason)
      {
         done++;
      }
   }

   if (stopReason)
   {
      // Best effort: leave the device attached for whatever runs next.
      benchTrigger("connect", line);
   }
   {
      UtlRscSnapshot rscEnd;
      UtlString rscLine;
      rscEnd.formatDelta(rscStart, "soak total", rscLine, done);
      fprintf(results, "%s\n", rscLine.data());
   }
   if (randomMode)
   {
      fprintf(results, "random mode: seed 0x%08x; mid-call cycles by notification: before op %d,"
              " after op %d, none %d; by band: %s %d, %s %d, %s %d\n",
              masterSeed, notifBefore, notifAfter, notifNone,
              bandName[0], bandCount[0], bandName[1], bandCount[1], bandName[2], bandCount[2]);
   }
   fprintf(results, "soak end: %d of %d cycles completed in %lu s; %s%s\n",
           done, cycles, (benchNowMs() - soakStart) / 1000,
           stopReason ? (benchFailure ? "STOPPED (BENCH FAILURE): " : "STOPPED: ") : "no hard failure",
           stopReason ? stopReason : "");
   fclose(results);
   printf("soak end: %d of %d cycles completed\n", done, cycles);
   fflush(stdout);

   CPPUNIT_ASSERT_MESSAGE("soak stopped on a bench failure (see results file)",
                          !(stopReason && benchFailure));
   CPPUNIT_ASSERT_MESSAGE("soak stopped on a hard failure (see results file)",
                          !(stopReason && !benchFailure));
   OsTask::delay(TEST_DELAY);
   checkForLeaks();
}

