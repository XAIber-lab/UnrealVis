#pragma once

#include "CoreMinimal.h"

/**
 * The measurement protocol, in one place.
 *
 * These four settle parameters and the noise threshold define what this project means by "measured".
 * They were derived once, from data, and they are cited by number in UnrealVis_Data_Numbers.md SSC.2 --
 * so every runner that produces a row of that document has to use the same ones.
 *
 * They used to be copy-pasted into AblationRunner.cpp and ABMeasureRunner.cpp, comment included. That
 * survived only because the two files never shared a translation unit; adding SplatSweep.cpp changed
 * how UBT buckets the unity build, put both in Module.UnrealVis.3.cpp, and the duplicate definitions
 * became a compile error (3 Aug). The error was the lucky outcome. The unlucky one was always
 * available: edit the tolerance in one runner, leave the other behind, and publish two tables that
 * look comparable and are not.
 */
namespace UnrealVisMeasure
{
	/** Run-to-run threshold measured in SSC.2: two identical loads differed by 8.4 % of frame time. */
	constexpr float NoiseThresholdPct = 8.4f;

	/** Half-window compared against the other half to decide the frame time has stopped moving. */
	constexpr int32 SettleHalfWindow = 30;

	/** Two consecutive halves within this are the same scene. */
	constexpr float SettleTolerancePct = 1.5f;

	/**
	 * How many times in a row the halves must agree.
	 *
	 * One agreement is not enough against a SLOW CLIMB. Measured 31 Jul: with the point cloud's frustum
	 * culling off, the octree keeps pulling in nodes for minutes, and the rise per 30-frame window can
	 * sit under the tolerance while the frame time is still on its way from 17 ms to 150 ms. A single
	 * comparison called that settled; two consecutive ones, with a tighter tolerance, do not.
	 */
	constexpr int32 SettleConsecutiveAgreements = 3;

	/** Hard stop, so a scene that never settles ends the phase with a warning instead of the run. */
	constexpr int32 SettleMaxFrames = 7200;
}
