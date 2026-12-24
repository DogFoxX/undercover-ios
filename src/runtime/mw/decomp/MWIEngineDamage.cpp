// From UndercoverMWPhysics by gaycoderprincess (../README.md), changed for this port. Mozilla Public License 2.0 (../LICENSE).
namespace MWIEngineDamage {
	EngineRacer* GetEngineRacer(uintptr_t ptr) {
		return (EngineRacer*)ptr;
	}

	bool IsBlown(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->IsBlown();
	}

	bool Blow(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->Blow();
	}

	void Sabotage(uintptr_t ptr, float f) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->Sabotage(f);
	}

	bool IsSabotaged(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->IsSabotaged();
	}

	void Repair(uintptr_t ptr) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->Repair();
	}
}
