// From UndercoverMWPhysics by gaycoderprincess (../README.md), changed for this port. Mozilla Public License 2.0 (../LICENSE).
namespace MWIInductable {
	EngineRacer* GetEngineRacer(uintptr_t ptr) {
		return (EngineRacer*)ptr;
	}

	enum eUCInductionType {
		INDUCTIONUC_NONE = 0,
		INDUCTIONUC_TURBO_CHARGER = 1,
		INDUCTIONUC_ROOTS_BLOWER = 2,
		INDUCTIONUC_CENTRIFUGAL_BLOWER = 3,
		INDUCTIONUC_TWINSCREW_BLOWER = 4,
	};

	int GetInductionType(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		if (rt::ReformedIsOn()) return INDUCTIONUC_NONE; // i think this is what crashes the game when you start driving in reformed?
		return pThis->InductionType();
	}

	float GetSpool(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->InductionSpool();
	}

	float GetCurrentPSI(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->GetInductionPSI();
	}

	float GetMaxPSI(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->GetMaxInductionPSI();
	}

	bool HasBlowoffValve(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return false;
	}

	bool HasBypassValve(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return false;
	}

	float GetRelativeTorqueGain(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		//return pThis->GetRelativeTorqueGain();
		return 1.0;
	}

	float GetBypassPosition(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return 0.0;
	}

	bool IsBlowoffOpened(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return false;
	}

	bool IsWastegateOpened(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return false;
	}
}
