//
// Copyright (C) 2026 SIP Spectrum, Inc. All rights reserved.
//
// $$
///////////////////////////////////////////////////////////////////////////////

#include <stdio.h>
#include <stdlib.h>

#include <sipxunittests.h>

#include <mp/MpMisc.h>
#include <mp/MpBuf.h>
#include <mp/MpAudioBuf.h>
#include <mp/MpBridgeAlgBase.h>
#include <mp/MpBridgeAlgSimple.h>
#include <mp/MpBridgeAlgLinear.h>

#define AGC_TEST_SAMPLES_PER_SEC    8000
#define AGC_TEST_SAMPLES_PER_FRAME  80
#define AGC_TEST_NUM_BUFFERS        64
#define AGC_TEST_PORTS              3

// Q5.10 gains (MP_FIXED_POINT): 1024 == 1.0.
#define GAIN_1X    MPF_BRIDGE_FLOAT(1.0f)
#define GAIN_HALF  MPF_BRIDGE_FLOAT(0.5f)

// Constant sample value of the input under test. Small enough that the
// maximum (8x) make-up gain cannot clip it.
#define TEST_SAMPLE  100

/**
*  Unit test for the bridge AGC make-up gain in MpBridgeAlgSimple and
*  MpBridgeAlgLinear: speech-type gating, the make-up gain cap, and the
*  speech <-> silence gain ramp.
*
*  Every case runs on both algorithms. The bridge is 3x3 with the default
*  (inverse unity) gain matrix, so output N is the sum of every input but N.
*  Input 0 is the input under test; inputs 1 and 2 carry silent all-zero
*  frames. Outputs 1 and 2 therefore each equal input 0 times its make-up
*  gain. (With only two ports Linear copies the input buffer straight to the
*  output, bypassing the gain code under test.)
*
*  Input frames carry a constant sample value and an explicitly set amplitude,
*  so the expected gain is exact: gain = weight * 32768 / amplitude, capped at
*  MP_BRIDGE_GAIN_MAKEUP_MAX (8x).
*/
class MpBridgeAlgAgcTest : public SIPX_UNIT_BASE_CLASS
{
   CPPUNIT_TEST_SUITE(MpBridgeAlgAgcTest);
   CPPUNIT_TEST(testAgcAmplitude);
   CPPUNIT_TEST(testAgcScaledGain);
   CPPUNIT_TEST(testSilentInputNotBoosted);
   CPPUNIT_TEST(testActiveInputLeveled);
   CPPUNIT_TEST(testUnknownSpeechTypeLeveled);
   CPPUNIT_TEST(testQuietActiveInputGainCapped);
   CPPUNIT_TEST(testWeightedInput);
   CPPUNIT_TEST(testActiveToSilentRamp);
   CPPUNIT_TEST(testSilentToActiveRamp);
   CPPUNIT_TEST_SUITE_END();

public:

   enum AlgType
   {
      ALG_SIMPLE,
      ALG_LINEAR,
      ALG_NUM
   };

   void setUp()
   {
      // In case an earlier test aborted without shutting down.
      mpShutdown();
      OsStatus res = mpStartUp(AGC_TEST_SAMPLES_PER_SEC,
                               AGC_TEST_SAMPLES_PER_FRAME,
                               AGC_TEST_NUM_BUFFERS, NULL, 0, NULL);
      CPPUNIT_ASSERT_EQUAL(OS_SUCCESS, res);
   }

   void tearDown()
   {
      // Return the output buffers before their pool is destroyed. The fixture
      // can outlive a test (and be reused), so they must not wait for it.
      releaseOutputs();
      mpShutdown();
   }

   // agcAmplitude(): measured amplitude for active audio, full scale for
   // silence / comfort noise / muted, and never 0.
   void testAgcAmplitude()
   {
      CPPUNIT_ASSERT_EQUAL((MpAudioSample)8192,
         MpBridgeAlgBase::agcAmplitude(makeFrame(0, MP_SPEECH_ACTIVE, 8192)));
      CPPUNIT_ASSERT_EQUAL((MpAudioSample)8192,
         MpBridgeAlgBase::agcAmplitude(makeFrame(0, MP_SPEECH_UNKNOWN, 8192)));
      CPPUNIT_ASSERT_EQUAL((MpAudioSample)8192,
         MpBridgeAlgBase::agcAmplitude(makeFrame(0, MP_SPEECH_TONE, 8192)));

      CPPUNIT_ASSERT_EQUAL((MpAudioSample)MpSpeechParams::MAX_AMPLITUDE,
         MpBridgeAlgBase::agcAmplitude(makeFrame(0, MP_SPEECH_SILENT, 500)));
      CPPUNIT_ASSERT_EQUAL((MpAudioSample)MpSpeechParams::MAX_AMPLITUDE,
         MpBridgeAlgBase::agcAmplitude(makeFrame(0, MP_SPEECH_COMFORT_NOISE, 500)));
      CPPUNIT_ASSERT_EQUAL((MpAudioSample)MpSpeechParams::MAX_AMPLITUDE,
         MpBridgeAlgBase::agcAmplitude(makeFrame(0, MP_SPEECH_MUTED, 500)));

      // Zero amplitude must not be returned (it is a divisor).
      CPPUNIT_ASSERT_EQUAL((MpAudioSample)1,
         MpBridgeAlgBase::agcAmplitude(makeFrame(0, MP_SPEECH_ACTIVE, 0)));
   }

   // agcScaledGain(): weight * full scale / amplitude, capped at 8x.
   void testAgcScaledGain()
   {
      // Full scale: gain is just the weight.
      CPPUNIT_ASSERT_EQUAL(GAIN_1X,
         MpBridgeAlgBase::agcScaledGain(GAIN_1X, MpSpeechParams::MAX_AMPLITUDE));
      CPPUNIT_ASSERT_EQUAL(GAIN_HALF,
         MpBridgeAlgBase::agcScaledGain(GAIN_HALF, MpSpeechParams::MAX_AMPLITUDE));

      // Quarter scale: 4x the weight.
      CPPUNIT_ASSERT_EQUAL(MPF_BRIDGE_FLOAT(4.0f),
         MpBridgeAlgBase::agcScaledGain(GAIN_1X, 8192));
      CPPUNIT_ASSERT_EQUAL(MPF_BRIDGE_FLOAT(2.0f),
         MpBridgeAlgBase::agcScaledGain(GAIN_HALF, 8192));

      // Exactly at the cap, then past it. Before the cap, amplitude 1000
      // gave 33554, which wrapped to a negative int16 gain (inverted audio).
      CPPUNIT_ASSERT_EQUAL(MP_BRIDGE_GAIN_MAKEUP_MAX,
         MpBridgeAlgBase::agcScaledGain(GAIN_1X, 4096));
      CPPUNIT_ASSERT_EQUAL(MP_BRIDGE_GAIN_MAKEUP_MAX,
         MpBridgeAlgBase::agcScaledGain(GAIN_1X, 1000));
      CPPUNIT_ASSERT_EQUAL(MP_BRIDGE_GAIN_MAKEUP_MAX,
         MpBridgeAlgBase::agcScaledGain(GAIN_1X, 1));
      CPPUNIT_ASSERT_EQUAL(MP_BRIDGE_GAIN_MAKEUP_MAX,
         MpBridgeAlgBase::agcScaledGain(GAIN_HALF, 1));

      CPPUNIT_ASSERT(MP_BRIDGE_GAIN_MAKEUP_MAX <= MP_BRIDGE_GAIN_MAX);
   }

   // A quiet silent or comfort-noise input is mixed at its weight, with no
   // make-up boost - on its very first frame too. The first frame checks that
   // the saved "previous" amplitude is gated on speech type as well; if it
   // were not, the frame would ramp down from an 8x boost.
   void testSilentInputNotBoosted()
   {
      for (int alg = 0; alg < ALG_NUM; alg++)
      {
         MpSpeechType types[] = {MP_SPEECH_SILENT, MP_SPEECH_COMFORT_NOISE};
         for (int t = 0; t < 2; t++)
         {
            MpBridgeAlgBase *pAlg = createAlg(alg);
            for (int frame = 0; frame < 3; frame++)
            {
               mixFrame(pAlg, makeFrame(TEST_SAMPLE, types[t], 500));
               assertOutputsConstant(alg, frame, TEST_SAMPLE);
            }
            delete pAlg;
         }
      }
   }

   // An active input at quarter scale is leveled up 4x.
   void testActiveInputLeveled()
   {
      for (int alg = 0; alg < ALG_NUM; alg++)
      {
         MpBridgeAlgBase *pAlg = createAlg(alg);
         for (int frame = 0; frame < 3; frame++)
         {
            mixFrame(pAlg, makeFrame(TEST_SAMPLE, MP_SPEECH_ACTIVE, 8192));
            assertOutputsConstant(alg, frame, TEST_SAMPLE * 4);
         }
         delete pAlg;
      }
   }

   // Frames with no VAD decision (MP_SPEECH_UNKNOWN) keep the make-up gain,
   // so flowgraphs that run no VAD behave as before.
   void testUnknownSpeechTypeLeveled()
   {
      for (int alg = 0; alg < ALG_NUM; alg++)
      {
         MpBridgeAlgBase *pAlg = createAlg(alg);
         mixFrame(pAlg, makeFrame(TEST_SAMPLE, MP_SPEECH_UNKNOWN, 8192));
         assertOutputsConstant(alg, 0, TEST_SAMPLE * 4);
         delete pAlg;
      }
   }

   // A quiet active input is boosted by at most 8x, and the output keeps the
   // input's sign. Before the cap, amplitude 1000 wrapped the int16 gain
   // negative and amplitude 0 / 1 overflowed it.
   void testQuietActiveInputGainCapped()
   {
      const MpAudioSample amplitudes[] = {1000, 1, 0};
      for (int alg = 0; alg < ALG_NUM; alg++)
      {
         for (int a = 0; a < 3; a++)
         {
            MpBridgeAlgBase *pAlg = createAlg(alg);
            for (int frame = 0; frame < 2; frame++)
            {
               mixFrame(pAlg, makeFrame(TEST_SAMPLE, MP_SPEECH_ACTIVE, amplitudes[a]));
               assertOutputsConstant(alg, frame, TEST_SAMPLE * 8);

               mixFrame(pAlg, makeFrame(-TEST_SAMPLE, MP_SPEECH_ACTIVE, amplitudes[a]));
               assertOutputsConstant(alg, frame, -TEST_SAMPLE * 8);
            }
            delete pAlg;
         }
      }
   }

   // The make-up gain scales the configured weight: a 0.5-weighted input is
   // mixed at 0.5x when silent and 2x at quarter-scale speech.
   void testWeightedInput()
   {
      for (int alg = 0; alg < ALG_NUM; alg++)
      {
         MpBridgeAlgBase *pAlg = createAlg(alg);
         pAlg->setGainMatrixValue(0, 1, GAIN_HALF); // input 0 -> output 1
         pAlg->setGainMatrixValue(0, 2, GAIN_HALF); // input 0 -> output 2

         mixFrame(pAlg, makeFrame(TEST_SAMPLE, MP_SPEECH_SILENT, 500));
         mixFrame(pAlg, makeFrame(TEST_SAMPLE, MP_SPEECH_SILENT, 500));
         assertOutputsConstant(alg, 1, TEST_SAMPLE / 2);

         mixFrame(pAlg, makeFrame(TEST_SAMPLE, MP_SPEECH_ACTIVE, 8192)); // ramp
         mixFrame(pAlg, makeFrame(TEST_SAMPLE, MP_SPEECH_ACTIVE, 8192));
         assertOutputsConstant(alg, 3, TEST_SAMPLE * 2);
         delete pAlg;
      }
   }

   // When an active input goes silent, the gain ramps smoothly across one
   // frame from the boosted gain down to the weight, then stays there.
   void testActiveToSilentRamp()
   {
      for (int alg = 0; alg < ALG_NUM; alg++)
      {
         MpBridgeAlgBase *pAlg = createAlg(alg);

         mixFrame(pAlg, makeFrame(TEST_SAMPLE, MP_SPEECH_ACTIVE, 8192));
         assertOutputsConstant(alg, 0, TEST_SAMPLE * 4);

         // Silence keeps the same measured amplitude: only the gating changes.
         mixFrame(pAlg, makeFrame(TEST_SAMPLE, MP_SPEECH_SILENT, 8192));
         assertOutputsRamp(alg, TEST_SAMPLE * 4, TEST_SAMPLE);

         mixFrame(pAlg, makeFrame(TEST_SAMPLE, MP_SPEECH_SILENT, 8192));
         assertOutputsConstant(alg, 2, TEST_SAMPLE);
         delete pAlg;
      }
   }

   // When a silent input starts talking, the gain ramps up across one frame.
   void testSilentToActiveRamp()
   {
      for (int alg = 0; alg < ALG_NUM; alg++)
      {
         MpBridgeAlgBase *pAlg = createAlg(alg);

         mixFrame(pAlg, makeFrame(TEST_SAMPLE, MP_SPEECH_SILENT, 8192));
         assertOutputsConstant(alg, 0, TEST_SAMPLE);

         mixFrame(pAlg, makeFrame(TEST_SAMPLE, MP_SPEECH_ACTIVE, 8192));
         assertOutputsRamp(alg, TEST_SAMPLE, TEST_SAMPLE * 4);

         mixFrame(pAlg, makeFrame(TEST_SAMPLE, MP_SPEECH_ACTIVE, 8192));
         assertOutputsConstant(alg, 2, TEST_SAMPLE * 4);
         delete pAlg;
      }
   }

protected:

   MpBufPtr mOutBufs[AGC_TEST_PORTS];

   static const char *algName(int alg)
   {
      return (alg == ALG_SIMPLE) ? "MpBridgeAlgSimple" : "MpBridgeAlgLinear";
   }

   MpBridgeAlgBase *createAlg(int alg)
   {
      if (alg == ALG_SIMPLE)
      {
         return new MpBridgeAlgSimple(AGC_TEST_PORTS, AGC_TEST_PORTS, TRUE,
                                      AGC_TEST_SAMPLES_PER_FRAME);
      }
      return new MpBridgeAlgLinear(AGC_TEST_PORTS, AGC_TEST_PORTS, TRUE,
                                   AGC_TEST_SAMPLES_PER_FRAME);
   }

   void releaseOutputs()
   {
      for (int i = 0; i < AGC_TEST_PORTS; i++)
      {
         mOutBufs[i].release();
      }
   }

   MpAudioBufPtr makeFrame(MpAudioSample value, MpSpeechType type,
                           MpAudioSample amplitude)
   {
      MpAudioBufPtr pBuf = MpMisc.RawAudioPool->getBuffer();
      CPPUNIT_ASSERT(pBuf.isValid());
      pBuf->setSamplesNumber(AGC_TEST_SAMPLES_PER_FRAME);
      MpAudioSample *pSamples = pBuf->getSamplesWritePtr();
      for (int i = 0; i < AGC_TEST_SAMPLES_PER_FRAME; i++)
      {
         pSamples[i] = value;
      }
      pBuf->setSpeechType(type);
      pBuf->setAmplitude(amplitude);
      return pBuf;
   }

   // Mix one frame: the given frame on input 0, silent zeros on inputs 1, 2.
   void mixFrame(MpBridgeAlgBase *pAlg, const MpAudioBufPtr &pTestFrame)
   {
      MpBufPtr inBufs[AGC_TEST_PORTS];
      inBufs[0] = pTestFrame;
      for (int i = 1; i < AGC_TEST_PORTS; i++)
      {
         inBufs[i] = makeFrame(0, MP_SPEECH_SILENT, 0);
      }
      releaseOutputs();

      CPPUNIT_ASSERT(pAlg->doMix(inBufs, AGC_TEST_PORTS,
                                 mOutBufs, AGC_TEST_PORTS,
                                 AGC_TEST_SAMPLES_PER_FRAME));
   }

   // Outputs 1 and 2 (which contain input 0) hold expected in every sample.
   void assertOutputsConstant(int alg, int frame, int expected)
   {
      for (int out = 1; out < AGC_TEST_PORTS; out++)
      {
         MpAudioBufPtr pOut = mOutBufs[out];
         CPPUNIT_ASSERT(pOut.isValid());
         const MpAudioSample *pSamples = pOut->getSamplesPtr();
         for (int i = 0; i < AGC_TEST_SAMPLES_PER_FRAME; i++)
         {
            if (pSamples[i] != expected)
            {
               char msg[256];
               snprintf(msg, sizeof(msg),
                        "%s: frame %d output %d sample %d is %d, expected %d",
                        algName(alg), frame, out, i, pSamples[i], expected);
               CPPUNIT_FAIL(msg);
               break; // one failure per output is enough
            }
         }
      }
   }

   // Outputs 1 and 2 ramp monotonically from start toward end: the first
   // sample is start, and the last is within one ramp step of end.
   void assertOutputsRamp(int alg, int start, int end)
   {
      // mulLinear() steps the gain by a truncated (end - start) / samplesPerFrame
      // per sample, so the last sample stops short of end by about one step
      // plus the accumulated truncation.
      const int tolerance = abs(end - start) * 2 / AGC_TEST_SAMPLES_PER_FRAME + 2;
      for (int out = 1; out < AGC_TEST_PORTS; out++)
      {
         MpAudioBufPtr pOut = mOutBufs[out];
         CPPUNIT_ASSERT(pOut.isValid());
         const MpAudioSample *pSamples = pOut->getSamplesPtr();
         char msg[256];

         snprintf(msg, sizeof(msg), "%s: output %d ramp starts at %d, expected %d",
                  algName(alg), out, pSamples[0], start);
         CPPUNIT_ASSERT_MESSAGE(msg, pSamples[0] == start);

         const int last = pSamples[AGC_TEST_SAMPLES_PER_FRAME - 1];
         snprintf(msg, sizeof(msg), "%s: output %d ramp ends at %d, expected %d +-%d",
                  algName(alg), out, last, end, tolerance);
         CPPUNIT_ASSERT_MESSAGE(msg, abs(last - end) <= tolerance);

         for (int i = 1; i < AGC_TEST_SAMPLES_PER_FRAME; i++)
         {
            const bool monotonic = (end < start) ? (pSamples[i] <= pSamples[i-1])
                                                 : (pSamples[i] >= pSamples[i-1]);
            snprintf(msg, sizeof(msg), "%s: output %d ramp not monotonic at sample %d (%d -> %d)",
                     algName(alg), out, i, pSamples[i-1], pSamples[i]);
            CPPUNIT_ASSERT_MESSAGE(msg, monotonic);
         }
      }
   }
};

CPPUNIT_TEST_SUITE_REGISTRATION(MpBridgeAlgAgcTest);
