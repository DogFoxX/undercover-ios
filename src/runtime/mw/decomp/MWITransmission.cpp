// From UndercoverMWPhysics by gaycoderprincess (../README.md), changed for this port. Mozilla Public License 2.0 (../LICENSE).
namespace MWITransmission {
	EngineRacer* GetEngineRacer(uintptr_t ptr) {
		return (EngineRacer*)ptr;
	}

	GearID GetGear(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->GetGear();
	}
	GearID GetTopGear(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->GetTopGear();
	}
	bool Shift(uintptr_t ptr, GearID gear, bool forceOnRemote = false) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->Shift(gear);
	}
	bool IsClutchEngaged(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->mClutch.mState == EngineRacer::Clutch::ENGAGED;
	}
	bool IsGearChanging(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->IsGearChanging();
	}
	bool IsReversing(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->IsReversing();
	}
	float GetSpeedometer(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->GetSpeedometer();
	}
	float GetMaxSpeedometer(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->GetMaxSpeedometer();
	}
	float GetDriveTorqueAtEngine(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->mDriveTorqueAtEngine;
	}
	float GetDriveTorque(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->GetDriveTorque();
	}
	float GetEngineBrakingTorque(uintptr_t ptr) { // todo this might not be correct
		auto pThis = GetEngineRacer(ptr);
		auto rpm = RPS2RPM(pThis->mAngularVelocity);
		float engine_torque = pThis->GetEngineTorque(rpm);
		return pThis->GetBrakingTorque(engine_torque, rpm);
	}
	float GetShiftPoint(uintptr_t ptr, GearID from_gear, GearID to_gear) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->GetShiftPoint(from_gear, to_gear);
	}
	ShiftStatus GetShiftStatus(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->GetShiftStatus();
	}
	ShiftPotential GetShiftPotential(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->GetShiftPotential();
	}
	bool DoClutchKick(uintptr_t ptr, float) { // todo?
		auto pThis = GetEngineRacer(ptr);
		return false;
	}
	float GetTorqueSplit(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->mMWInfo->TORQUE_SPLIT;
	}
	float GetTotalShiftTime(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->mGearShiftTimer; // todo is this correct
	}
	ClutchState GetClutchState(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		switch (pThis->mClutch.mState) {
			case EngineRacer::Clutch::DISENGAGED:
				return CLUTCH_STATE_DISENGAGED;
			case EngineRacer::Clutch::ENGAGING:
				return pThis->mClutch.mShiftingUp ? CLUTCH_STATE_UPSHIFT : CLUTCH_STATE_DOWNSHIFT;
			case EngineRacer::Clutch::ENGAGED:
			default:
				return CLUTCH_STATE_ENGAGED;
		}
	}
	float GetTimeUntilTransition(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->mGearShiftTimer;
	}
	float GetClutchPosition(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return 0.0; // todo
	}
	float GetClutchGrind(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return 0.0; // todo
	}
	void SetTransmissionOverride(uintptr_t ptr, eTransmissionOverride transmission) {
		auto pThis = GetEngineRacer(ptr);
		pThis->mTransmissionOverride = transmission;
	}
	eTransmissionOverride GetTransmissionOverride(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->mTransmissionOverride;
	}
	float GetPerfectLaunchError(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return 1.0; // todo
	}
}
