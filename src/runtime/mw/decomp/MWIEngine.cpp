// From UndercoverMWPhysics by gaycoderprincess (../README.md), changed for this port. Mozilla Public License 2.0 (../LICENSE).
namespace MWIEngine {
	EngineRacer* GetEngineRacer(uintptr_t ptr) {
		return (EngineRacer*)ptr;
	}

	float GetRPM(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->GetRPM();
	}
	float GetEngineBogRPM(uintptr_t ptr) { // todo
		auto pThis = GetEngineRacer(ptr);
		return pThis->GetRPM();
	}
	float GetRedline(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->GetRedline();
	}
	float GetMaxRPM(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->GetMaxRPM();
	}
	float GetMinRPM(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->GetMinRPM();
	}
	float GetPeakTorqueRPM(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->GetPeakTorqueRPM();
	}
	float GetTorqueRatio(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return 1.0; // todo
	}
	void MatchSpeed(uintptr_t ptr, float f) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->MatchSpeed(f);
	}
	float GetNOSCapacity(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->GetNOSCapacity();
	}
	void SetNOSCapacity(uintptr_t ptr, float f) {
		auto pThis = GetEngineRacer(ptr);
		pThis->mNOSCapacity = f;
	}
	bool IsNOSEngaged(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->IsNOSEngaged();
	}
	float GetNOSFlowRate(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->GetNOSFlowRate();
	}
	float GetNOSBoost(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->GetNOSBoost();
	}
	bool HasNOS(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->HasNOS();
	}
	bool CanUseNOS(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		//return pThis->mNOSCapacity > 0.0;
		return true; // is this the delay for nos usage at the start of a race?
	}
	void ChargeNOS(uintptr_t ptr, float charge) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->ChargeNOS(charge);
	}
	float GetMaxHorsePower(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->GetMaxHorsePower();
	}
	float GetMinHorsePower(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->GetMinHorsePower();
	}
	float GetHorsePower(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->GetHorsePower();
	}
	float GetThrottle(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->mThrottle;
	}
	bool IsTractionControlOn(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return false; // todo
	}
	int GetTractionControlLevel(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return 0;
	}
	void SetTractionControlLevel(uintptr_t ptr, int) {
		auto pThis = GetEngineRacer(ptr);

	}
	float GetEngineTemperature(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return 50.0; // todo
	}
	float GetPeakTorque(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->mPeakTorque;
	}
}
