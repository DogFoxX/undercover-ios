// From UndercoverMWPhysics by gaycoderprincess (../README.md), changed for this port. Mozilla Public License 2.0 (../LICENSE).
namespace MWITiptronic {
	EngineRacer* GetEngineRacer(uintptr_t ptr) {
		return (EngineRacer*)ptr;
	}

	bool SportShift(uintptr_t ptr, GearID gear) {
		auto pThis = GetEngineRacer(ptr);
		return pThis->SportShift(gear);
	}
}
