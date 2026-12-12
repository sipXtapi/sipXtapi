//
// Copyright (C) 2026 SIP Spectrum, Inc. All rights reserved.
//
// $$
///////////////////////////////////////////////////////////////////////////////

#include <stdio.h>

#include <sipxunittests.h>

#include <mp/MpTypes.h>
#include <mp/MpVadBase.h>
#include <mp/MpVadSimple.h>
#include <mp/MpVadEnergyAdaptive.h>

#define VAD_TEST_MAX_SAMPLES   960   ///< 20ms at 48kHz.

// Default tuning of MpVadEnergyAdaptive, mirrored here.
#define DEFAULT_MIN_ENERGY     10000
#define DEFAULT_HANGOVER_MS    250

/**
*  Unit test for MpVadEnergyAdaptive.
*
*  Frames are a square wave of +-level, whose energy is exact:
*  energy(level) = ((level*level) >> 8) << 8, i.e. about level^2.
*  Reference levels used below (default MinimumEnergy is 10000):
*   - 0    : digital silence.
*   - 90   : energy 7936, just under the absolute floor.
*   - 150  : energy 22272, quiet speech on a clean line.
*   - 400  : energy 160000, steady background noise on a noisy line.
*   - 700  : energy 489984, about 3x the noise - under the default 4x margin.
*   - 1000 : energy ~1e6, about 6x the noise - speech over it.
*   - 3000 : energy ~9e6, normal speech.
*/
class MpVadEnergyAdaptiveTest : public SIPX_UNIT_BASE_CLASS
{
   CPPUNIT_TEST_SUITE(MpVadEnergyAdaptiveTest);
   CPPUNIT_TEST(testNotInitialized);
   CPPUNIT_TEST(testFactory);
   CPPUNIT_TEST(testEnergy);
   CPPUNIT_TEST(testEnergyNoOverflow);
   CPPUNIT_TEST(testMatchesSimpleOnCleanLine);
   CPPUNIT_TEST(testMinimumEnergyFloor);
   CPPUNIT_TEST(testNoisyLineReadsSilent);
   CPPUNIT_TEST(testSpeechMargin);
   CPPUNIT_TEST(testHangover);
   CPPUNIT_TEST(testHangoverRearm);
   CPPUNIT_TEST(testHangoverParam);
   CPPUNIT_TEST(testUnknownParam);
   CPPUNIT_TEST(testCalcEnergyOnly);
   CPPUNIT_TEST(testResetKeepsParams);
   CPPUNIT_TEST(testNoiseFloorRisesSlowly);
   CPPUNIT_TEST_SUITE_END();

public:

   void setUp()
   {
      mpVad = new MpVadEnergyAdaptive();
   }

   void tearDown()
   {
      delete mpVad;
      mpVad = NULL;
   }

   // Without init() there is no sample rate, so no decision.
   void testNotInitialized()
   {
      CPPUNIT_ASSERT_EQUAL(MP_SPEECH_UNKNOWN, process(mpVad, 3000, 80));
      CPPUNIT_ASSERT_EQUAL(0, mpVad->getEnergy());
   }

   // The factory creates this VAD by name, and as the default algorithm.
   void testFactory()
   {
      MpVadBase *pVad = MpVadBase::createVad(MpVadEnergyAdaptive::name);
      CPPUNIT_ASSERT(dynamic_cast<MpVadEnergyAdaptive*>(pVad) != NULL);
      delete pVad;

      MpVadBase::setDefaultAlgorithm("EnergyAdaptive");
      pVad = MpVadBase::createVad();
      CPPUNIT_ASSERT(dynamic_cast<MpVadEnergyAdaptive*>(pVad) != NULL);
      delete pVad;

      // Restore the library default.
      MpVadBase::setDefaultAlgorithm("");
      pVad = MpVadBase::createVad();
      CPPUNIT_ASSERT(dynamic_cast<MpVadSimple*>(pVad) != NULL);
      delete pVad;
   }

   // getEnergy() is the mean per-sample energy, so it does not depend on the
   // frame size.
   void testEnergy()
   {
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, mpVad->init(8000));
      CPPUNIT_ASSERT_EQUAL(0, mpVad->getEnergy());

      process(mpVad, 3000, 80);
      CPPUNIT_ASSERT_EQUAL(energy(3000), mpVad->getEnergy());
      process(mpVad, 3000, 160);
      CPPUNIT_ASSERT_EQUAL(energy(3000), mpVad->getEnergy());
      process(mpVad, 0, 80);
      CPPUNIT_ASSERT_EQUAL(0, mpVad->getEnergy());
   }

   // A 20ms frame at 48kHz near full scale used to overflow the int energy
   // sum, so it read as negative energy - silence. Same for MpVadSimple.
   void testEnergyNoOverflow()
   {
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, mpVad->init(48000));
      // Quiet frames first: the first frame seeds the noise floor.
      processFrames(mpVad, 0, 960, 5);
      CPPUNIT_ASSERT_EQUAL(MP_SPEECH_ACTIVE, process(mpVad, 32767, 960));
      CPPUNIT_ASSERT_EQUAL(energy(32767), mpVad->getEnergy());

      MpVadSimple simple;
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, simple.init(48000));
      CPPUNIT_ASSERT_EQUAL(MP_SPEECH_ACTIVE, process(&simple, 32767, 960));
      CPPUNIT_ASSERT_EQUAL(energy(32767), simple.getEnergy());
   }

   // On a clean line, with hangover off, every decision matches MpVadSimple.
   void testMatchesSimpleOnCleanLine()
   {
      int hangover = 0;
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, mpVad->setParam("HangoverMs", &hangover));
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, mpVad->init(8000));
      MpVadSimple simple;
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, simple.init(8000));

      const int levels[] = {0, 0, 0, 3000, 3000, 150, 0, 90, 150, 0, 3000, 0, 0};
      for (unsigned i = 0; i < sizeof(levels)/sizeof(levels[0]); i++)
      {
         MpSpeechType expected = process(&simple, levels[i], 80);
         MpSpeechType actual = process(mpVad, levels[i], 80);
         char msg[128];
         snprintf(msg, sizeof(msg), "frame %u, level %d", i, levels[i]);
         CPPUNIT_ASSERT_EQUAL_MESSAGE(msg, expected, actual);
      }
   }

   // MinimumEnergy is a floor for the threshold: a frame well above a quiet
   // line's noise floor but under MinimumEnergy is still silence.
   void testMinimumEnergyFloor()
   {
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, mpVad->init(8000));
      processFrames(mpVad, 0, 80, 10);

      // 7936 is ~40x the noise floor, but under the default 10000.
      CPPUNIT_ASSERT_EQUAL(MP_SPEECH_SILENT, process(mpVad, 90, 80));

      int minEnergy = 5000;
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, mpVad->setParam("MinimumEnergy", &minEnergy));
      CPPUNIT_ASSERT_EQUAL(MP_SPEECH_ACTIVE, process(mpVad, 90, 80));
   }

   // Steady background noise louder than MinimumEnergy reads as silence once
   // the noise floor has its measure - from the first frame - where
   // MpVadSimple calls it speech. Speech over the noise is still detected.
   void testNoisyLineReadsSilent()
   {
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, mpVad->init(8000));
      MpVadSimple simple;
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, simple.init(8000));

      for (int frame = 0; frame < 200; frame++)
      {
         CPPUNIT_ASSERT_EQUAL(MP_SPEECH_ACTIVE, process(&simple, 400, 80));
         CPPUNIT_ASSERT_EQUAL(MP_SPEECH_SILENT, process(mpVad, 400, 80));
      }

      // About 3x the noise: under the default 4x margin.
      CPPUNIT_ASSERT_EQUAL(MP_SPEECH_SILENT, process(mpVad, 700, 80));

      // About 6x the noise: speech.
      CPPUNIT_ASSERT_EQUAL(MP_SPEECH_ACTIVE, process(mpVad, 1000, 80));
   }

   // SpeechMargin sets how far over the noise floor speech must be; values
   // under 1 are rejected and leave the margin unchanged.
   void testSpeechMargin()
   {
      int margin = 2;
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, mpVad->setParam("SpeechMargin", &margin));
      int hangover = 0;
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, mpVad->setParam("HangoverMs", &hangover));
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, mpVad->init(8000));

      processFrames(mpVad, 400, 80, 20);
      CPPUNIT_ASSERT_EQUAL(MP_SPEECH_ACTIVE, process(mpVad, 700, 80));
      process(mpVad, 400, 80);

      int badMargin = 0;
      CPPUNIT_ASSERT_EQUAL(OS_FAILED, mpVad->setParam("SpeechMargin", &badMargin));
      badMargin = -3;
      CPPUNIT_ASSERT_EQUAL(OS_FAILED, mpVad->setParam("SpeechMargin", &badMargin));
      CPPUNIT_ASSERT_EQUAL(MP_SPEECH_ACTIVE, process(mpVad, 700, 80));
      process(mpVad, 400, 80);

      // Margin 1: anything over the noise floor is speech.
      margin = 1;
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, mpVad->setParam("SpeechMargin", &margin));
      CPPUNIT_ASSERT_EQUAL(MP_SPEECH_ACTIVE, process(mpVad, 450, 80));
   }

   // After speech ends, ACTIVE is held for HangoverMs (rounded up to whole
   // frames), then the decision drops to SILENT.
   void testHangover()
   {
      // 250ms of 10ms frames at 8kHz and 16kHz: exactly 25 frames.
      CPPUNIT_ASSERT_EQUAL(25, countHangoverFrames(8000, 80));
      CPPUNIT_ASSERT_EQUAL(25, countHangoverFrames(16000, 160));
      // 250ms of 20ms frames at 48kHz: rounds up to 13 frames (260ms).
      CPPUNIT_ASSERT_EQUAL(13, countHangoverFrames(48000, 960));
   }

   // Speech during the hangover restarts the full hangover.
   void testHangoverRearm()
   {
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, mpVad->init(8000));
      processFrames(mpVad, 0, 80, 5);

      CPPUNIT_ASSERT_EQUAL(MP_SPEECH_ACTIVE, process(mpVad, 3000, 80));
      for (int frame = 0; frame < 20; frame++)
      {
         CPPUNIT_ASSERT_EQUAL(MP_SPEECH_ACTIVE, process(mpVad, 0, 80));
      }
      CPPUNIT_ASSERT_EQUAL(MP_SPEECH_ACTIVE, process(mpVad, 3000, 80));
      CPPUNIT_ASSERT_EQUAL(25, countActiveFrames(mpVad, 0, 80, 100));
   }

   // HangoverMs can be set before or after init(); 0 turns hangover off and
   // a negative value is taken as 0.
   void testHangoverParam()
   {
      int hangover = 0;
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, mpVad->setParam("HangoverMs", &hangover));
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, mpVad->init(8000));
      process(mpVad, 3000, 80);
      CPPUNIT_ASSERT_EQUAL(0, countActiveFrames(mpVad, 0, 80, 100));

      // After init() the sample count is recomputed for the stream's rate.
      hangover = 100;
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, mpVad->setParam("HangoverMs", &hangover));
      process(mpVad, 3000, 80);
      CPPUNIT_ASSERT_EQUAL(10, countActiveFrames(mpVad, 0, 80, 100));

      hangover = -50;
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, mpVad->setParam("HangoverMs", &hangover));
      process(mpVad, 3000, 80);
      CPPUNIT_ASSERT_EQUAL(0, countActiveFrames(mpVad, 0, 80, 100));
   }

   void testUnknownParam()
   {
      int value = 1;
      CPPUNIT_ASSERT_EQUAL(OS_FAILED, mpVad->setParam("NoSuchParam", &value));
   }

   // calcEnergyOnly measures the energy and returns the caller's speech type,
   // without touching the noise floor or the hangover.
   void testCalcEnergyOnly()
   {
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, mpVad->init(8000));
      processFrames(mpVad, 400, 80, 20); // noise floor ~160000

      MpSpeechParams params;
      params.mSpeechType = MP_SPEECH_COMFORT_NOISE;
      MpAudioSample samples[VAD_TEST_MAX_SAMPLES];

      // Loud frames: would arm the hangover if run through the detector.
      fillFrame(samples, 3000, 80);
      for (int frame = 0; frame < 5; frame++)
      {
         CPPUNIT_ASSERT_EQUAL(MP_SPEECH_COMFORT_NOISE,
                              mpVad->processFrame(0, samples, 80, params, TRUE));
         CPPUNIT_ASSERT_EQUAL(energy(3000), mpVad->getEnergy());
      }

      // Silent frames: would pull the noise floor down to the minimum.
      fillFrame(samples, 0, 80);
      for (int frame = 0; frame < 5; frame++)
      {
         CPPUNIT_ASSERT_EQUAL(MP_SPEECH_COMFORT_NOISE,
                              mpVad->processFrame(0, samples, 80, params, TRUE));
      }

      // No hangover armed, and the floor still holds the noise: ~3x the noise
      // is silence (on a lowered floor it would be speech).
      CPPUNIT_ASSERT_EQUAL(MP_SPEECH_SILENT, process(mpVad, 700, 80));
   }

   // reset() drops the adaptive state but keeps the configured parameters.
   void testResetKeepsParams()
   {
      int hangover = 0;
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, mpVad->setParam("HangoverMs", &hangover));
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, mpVad->init(8000));

      processFrames(mpVad, 400, 80, 20); // noise floor ~160000
      CPPUNIT_ASSERT_EQUAL(MP_SPEECH_SILENT, process(mpVad, 150, 80));

      mpVad->reset();
      CPPUNIT_ASSERT_EQUAL(0, mpVad->getEnergy());

      // Floor re-learned from a quiet line: quiet speech is detected again.
      processFrames(mpVad, 0, 80, 5);
      CPPUNIT_ASSERT_EQUAL(MP_SPEECH_ACTIVE, process(mpVad, 150, 80));
      // HangoverMs is still 0.
      CPPUNIT_ASSERT_EQUAL(0, countActiveFrames(mpVad, 0, 80, 100));
   }

   // When the background noise steps up, the floor leaks up to it slowly
   // (sustained speech must not be absorbed into the floor), so the new noise
   // reads as speech for a while and then as silence.
   void testNoiseFloorRisesSlowly()
   {
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, mpVad->init(8000));
      processFrames(mpVad, 0, 80, 10);

      int frames = 0;
      const int maxFrames = 10000; // 100s of 10ms frames
      while (frames < maxFrames && process(mpVad, 400, 80) == MP_SPEECH_ACTIVE)
      {
         frames++;
      }

      char msg[128];
      snprintf(msg, sizeof(msg), "noise read as speech for %d frames", frames);
      // Not absorbed quickly: at least 10s of 10ms frames.
      CPPUNIT_ASSERT_MESSAGE(msg, frames >= 1000);
      // But absorbed eventually.
      CPPUNIT_ASSERT_MESSAGE(msg, frames < maxFrames);
      // And it stays silence once absorbed.
      CPPUNIT_ASSERT_EQUAL(0, countActiveFrames(mpVad, 400, 80, 100));
   }

protected:

   MpVadEnergyAdaptive *mpVad;

   // Energy of a +-level square wave, as the VADs compute it.
   static int energy(int level)
   {
      return ((level * level) >> 8) << 8;
   }

   static void fillFrame(MpAudioSample *pSamples, int level, unsigned numSamples)
   {
      for (unsigned i = 0; i < numSamples; i++)
      {
         pSamples[i] = (MpAudioSample)((i & 1) ? -level : level);
      }
   }

   static MpSpeechType process(MpVadBase *pVad, int level, unsigned numSamples)
   {
      MpAudioSample samples[VAD_TEST_MAX_SAMPLES];
      CPPUNIT_ASSERT(numSamples <= VAD_TEST_MAX_SAMPLES);
      fillFrame(samples, level, numSamples);
      MpSpeechParams params;
      return pVad->processFrame(0, samples, numSamples, params);
   }

   static void processFrames(MpVadBase *pVad, int level, unsigned numSamples,
                             int numFrames)
   {
      for (int i = 0; i < numFrames; i++)
      {
         process(pVad, level, numSamples);
      }
   }

   // Feed frames at level until one reads SILENT; returns how many read
   // ACTIVE first (maxFrames if none did).
   static int countActiveFrames(MpVadBase *pVad, int level,
                                unsigned numSamples, int maxFrames)
   {
      int count = 0;
      while (count < maxFrames &&
             process(pVad, level, numSamples) == MP_SPEECH_ACTIVE)
      {
         count++;
      }
      return count;
   }

   // Hangover length, in frames, after a single speech frame on a quiet line.
   static int countHangoverFrames(int samplesPerSec, unsigned samplesPerFrame)
   {
      MpVadEnergyAdaptive vad;
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, vad.init(samplesPerSec));
      processFrames(&vad, 0, samplesPerFrame, 5);
      CPPUNIT_ASSERT_EQUAL(MP_SPEECH_ACTIVE, process(&vad, 3000, samplesPerFrame));
      return countActiveFrames(&vad, 0, samplesPerFrame, 1000);
   }
};

CPPUNIT_TEST_SUITE_REGISTRATION(MpVadEnergyAdaptiveTest);
