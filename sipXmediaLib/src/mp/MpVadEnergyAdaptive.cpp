//
// Copyright (C) 2026 SIP Spectrum, Inc. All rights reserved.
//
// $$
///////////////////////////////////////////////////////////////////////////////

// SYSTEM INCLUDES
#include <string.h>

// APPLICATION INCLUDES
#include <os/OsIntTypes.h>
#include <os/OsSysLog.h>
#include <mp/MpVadBase.h>
#include <mp/MpVadEnergyAdaptive.h>

// DEFINES
#define ENERGY_SHIFT          8     ///< Per-sample square is scaled down by this.

// Tunable defaults (overridable via setParam).
#define DEFAULT_MIN_ENERGY    10000 ///< Absolute threshold floor (== MpVadSimple).
#define DEFAULT_SPEECH_MARGIN 4     ///< Speech energy must exceed noise floor by this.
#define DEFAULT_HANGOVER_MS   250   ///< Hold ACTIVE this long after energy drops.
#define DEFAULT_NOISE_RISE_MS 1000  ///< Noise floor doubles this often while energy stays above it.

// Noise-floor estimator tuning (fixed).
#define NOISE_FLOOR_MIN       200   ///< Floor never drops below this (avoids zero threshold).
#define NOISE_SEED_HEADROOM   2     ///< The first frame seeds the floor this many margins below it.

// STATIC VARIABLE INITIALIZATIONS
const char *MpVadEnergyAdaptive::name = "EnergyAdaptive";

/* //////////////////////////// PUBLIC //////////////////////////////////// */

/* ============================ CREATORS ================================== */

MpVadEnergyAdaptive::MpVadEnergyAdaptive()
: mSamplesPerSecond(0)
, mMinEnergy(DEFAULT_MIN_ENERGY)
, mSpeechMargin(DEFAULT_SPEECH_MARGIN)
, mHangoverMs(DEFAULT_HANGOVER_MS)
, mHangoverSamples(0)
, mNoiseRiseMs(DEFAULT_NOISE_RISE_MS)
, mNoiseRiseSamples(0)
{
   resetState();
}

MpVadEnergyAdaptive::~MpVadEnergyAdaptive()
{
}

OsStatus MpVadEnergyAdaptive::init(int samplesPerSec)
{
   mSamplesPerSecond = samplesPerSec;
   // Convert the hangover and noise rise times to sample counts for this
   // stream's rate.
   mHangoverSamples = (mHangoverMs * mSamplesPerSecond) / 1000;
   updateNoiseRiseSamples();
   resetState();
   return OS_SUCCESS;
}

void MpVadEnergyAdaptive::resetState()
{
   mLastFrameSize = 0;
   mLastEnergy = 0;
   mNoiseFloor = 0;
   mHangoverSamplesLeft = 0;
   mHaveNoiseEstimate = FALSE;
}

void MpVadEnergyAdaptive::reset()
{
   // Drop per-stream adaptation but keep configured parameters.
   resetState();
}

void MpVadEnergyAdaptive::updateNoiseRiseSamples()
{
   // The floor grows by floor * frameSamples / mNoiseRiseSamples each frame,
   // i.e. exponentially with time constant mNoiseRiseSamples. For it to double
   // in mNoiseRiseMs, the time constant is mNoiseRiseMs / ln(2) (1/ln(2) is
   // 1.4427). Never 0: it is a divisor.
   mNoiseRiseSamples =
      (int)(((int64_t)mNoiseRiseMs * mSamplesPerSecond * 14427) / 10000000);
   if (mNoiseRiseSamples < 1)
      mNoiseRiseSamples = 1;
}

void MpVadEnergyAdaptive::followNoiseFloorMin(int oldFloorMin)
{
   // A floor held at the old minimum (no noise above it was measured) moves
   // to the new one, so a changed MinimumEnergy or SpeechMargin takes effect
   // at once. A floor above it is a real noise measurement, and is kept.
   if (mHaveNoiseEstimate && mNoiseFloor <= oldFloorMin)
      mNoiseFloor = noiseFloorMin();
}

int MpVadEnergyAdaptive::noiseFloorMin() const
{
   // Below MinimumEnergy / SpeechMargin the floor cannot affect a decision -
   // the threshold is MinimumEnergy either way - so it is kept from falling
   // further. Then, when the background noise steps up, the floor starts
   // rising from there rather than from digital silence.
   int floorMin = mMinEnergy / mSpeechMargin;
   return (floorMin > NOISE_FLOOR_MIN) ? floorMin : NOISE_FLOOR_MIN;
}

/* ============================ MANIPULATORS ============================== */

int MpVadEnergyAdaptive::getEnergy() const
{
   if ((mSamplesPerSecond == 0) || (mLastFrameSize == 0))
      return 0;
   // Mean per-sample weighted energy, rescaled - frame-size independent.
   return (int)((mLastEnergy / mLastFrameSize) << ENERGY_SHIFT);
}

MpSpeechType MpVadEnergyAdaptive::processFrame(uint32_t packetTimeStamp,
                                               const MpAudioSample* pBuf,
                                               unsigned inSamplesNum,
                                               const MpSpeechParams &speechParams,
                                               UtlBoolean calcEnergyOnly)
{
   if (mSamplesPerSecond == 0)
      return MP_SPEECH_UNKNOWN;

   // Compute frame energy (same metric as MpVadSimple). 64-bit, since 960
   // near-full-scale samples (20ms at 48kHz) overflow an int.
   int64_t energy = 0;
   for (unsigned i = 0; i < inSamplesNum; i++)
      energy += ((int)pBuf[i] * (int)pBuf[i]) >> ENERGY_SHIFT;

   mLastFrameSize = inSamplesNum;
   mLastEnergy = energy;

   // Use the frame-size-normalized energy for all VAD decisions so the noise
   // floor and thresholds stay in consistent units across codec frame sizes.
   const int frameEnergy = getEnergy();

   if (calcEnergyOnly)
   {
      // Caller only wants the energy; don't run/alter the detector.
      return speechParams.mSpeechType;
   }

   // --- Adaptive noise floor (minimum statistics with a timed upward rise) ---
   // Instant-track downward captures the true noise minimum even between
   // words. Upward, the floor doubles every NoiseRiseMs while the energy stays
   // above it: that follows a rise in the background level within seconds,
   // while the natural pauses in speech keep pulling the floor back down, so
   // talking is not absorbed into it.
   if (!mHaveNoiseEstimate)
   {
      // Seed below the first frame, so that a stream starting mid-speech
      // reads ACTIVE right away (seeding at the frame's energy would read it,
      // and speech like it, as SILENT until a pause). A stream starting on
      // steady noise reads ACTIVE until the floor has risen to it - about
      // log2(NOISE_SEED_HEADROOM) * NoiseRiseMs.
      mNoiseFloor = frameEnergy / (NOISE_SEED_HEADROOM * mSpeechMargin);
      mHaveNoiseEstimate = TRUE;
   }
   else if (frameEnergy < mNoiseFloor)
   {
      mNoiseFloor = frameEnergy;
   }
   else
   {
      int64_t floor = (int64_t)mNoiseFloor;
      floor += (floor * mLastFrameSize) / mNoiseRiseSamples + 1;
      // Rising past the frame's energy would only be undone by the next frame.
      mNoiseFloor = (floor > frameEnergy) ? frameEnergy : (int)floor;
   }
   const int floorMin = noiseFloorMin();
   if (mNoiseFloor < floorMin)
      mNoiseFloor = floorMin;

   // Speech threshold: a margin above the noise floor, but never below the
   // absolute minimum. 64-bit math avoids overflow when the floor is large.
   int64_t threshold = (int64_t)mNoiseFloor * mSpeechMargin;
   if (threshold < mMinEnergy)
      threshold = mMinEnergy;

   // --- Decision with hangover ---
   MpSpeechType result;
   if ((int64_t)frameEnergy > threshold)
   {
      // Active speech - (re)arm the hangover hold.
      mHangoverSamplesLeft = mHangoverSamples;
      result = MP_SPEECH_ACTIVE;
   }
   else if (mHangoverSamplesLeft > 0)
   {
      // Below threshold but still within the hangover window.
      mHangoverSamplesLeft -= mLastFrameSize;
      result = MP_SPEECH_ACTIVE;
   }
   else
   {
      result = MP_SPEECH_SILENT;
   }

#if 0
   // --- TEMP VAD diagnostic (remove when done) ---
   {
      static unsigned sVadDbgCounter = 0;
      if ((sVadDbgCounter++ % 50) == 0)
      {
         OsSysLog::add(FAC_MP, PRI_DEBUG,
            "VADDBG %s energy=%d noiseFloor=%d threshold=%d margin=%d hangoverLeft=%d result=%s",
            mName.data(), frameEnergy, mNoiseFloor, (int)threshold, mSpeechMargin,
            mHangoverSamplesLeft, (result == MP_SPEECH_ACTIVE) ? "ACTIVE" : "SILENT");
      }
   }
   // --- end diagnostic ---
#endif

   return result;
}

OsStatus MpVadEnergyAdaptive::setParam(const char* paramName, void* value)
{
   if (strcmp(paramName, "MinimumEnergy") == 0)
   {
      const int oldFloorMin = noiseFloorMin();
      mMinEnergy = *(int*)value;
      followNoiseFloorMin(oldFloorMin);
      return OS_SUCCESS;
   }
   else if (strcmp(paramName, "SpeechMargin") == 0)
   {
      int margin = *(int*)value;
      if (margin >= 1)
      {
         const int oldFloorMin = noiseFloorMin();
         mSpeechMargin = margin;
         followNoiseFloorMin(oldFloorMin);
         return OS_SUCCESS;
      }
   }
   else if (strcmp(paramName, "HangoverMs") == 0)
   {
      mHangoverMs = *(int*)value;
      if (mHangoverMs < 0)
         mHangoverMs = 0;
      // Recompute the sample count if we already know the rate.
      if (mSamplesPerSecond > 0)
         mHangoverSamples = (mHangoverMs * mSamplesPerSecond) / 1000;
      return OS_SUCCESS;
   }
   else if (strcmp(paramName, "NoiseRiseMs") == 0)
   {
      int riseMs = *(int*)value;
      if (riseMs >= 1)
      {
         mNoiseRiseMs = riseMs;
         updateNoiseRiseSamples();
         return OS_SUCCESS;
      }
   }
   return OS_FAILED;
}

/* ============================ FUNCTIONS ================================= */
