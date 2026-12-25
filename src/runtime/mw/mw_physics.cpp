// MW Physics (README.md): UndercoverMWPhysics' engine, gearbox, suspension and tyres in place of the game's.
//
// The plugin gives the PC game new objects for them. Here the game makes its own ones as ever (EngineRacer,
// ChassisHuman, ChassisSimple), and the tables of functions they are used through are changed for ones whose entries
// lead to the plugin's code. So the game's memory, its lists and its destructors stay as they are, and a car that
// isn't to drive this way is all the game's.
#include "../mw_physics.h"

#include <atomic>
#include <cstdlib>
#include <map>
#include <mutex>
#include <set>
#include <tuple>
#include <type_traits>

#include "../cheats.h"
#include "../mods.h"
#include "game.h"

namespace mw {

thread_local Call* Call::now;

static bool g_on, g_rivals, g_police;
static bool bRevLimiter = true;

#pragma clang diagnostic push  // (as the plugin has it)
#pragma clang diagnostic ignored "-Wlogical-op-parentheses"
#pragma clang diagnostic ignored "-Wunused-variable"
#pragma clang diagnostic ignored "-Wreorder-ctor"
#include "decomp/ConversionUtil.h"
#include "decomp/UMathExtras.h"
#include "decomp/AverageWindow.h"
#include "decomp/MWCarTuning.h"
#include "decomp/Physics.h"
#include "decomp/MWWheel.h"
#include "decomp/MWChassisBase.h"
#include "decomp/SuspensionRacer.h"
#include "decomp/SuspensionSimple.h"
#include "decomp/EngineRacer.h"
#include "decomp/MWIChassis.cpp"
#include "decomp/MWIRaceEngine.cpp"
#include "decomp/MWITiptronic.cpp"
#include "decomp/MWIEngineDamage.cpp"
#include "decomp/MWIInductable.cpp"
#include "decomp/MWITransmission.cpp"
#include "decomp/MWIEngine.cpp"
#include "decomp/MWWheel.cpp"
#include "decomp/MWChassisBase.cpp"
#include "decomp/SuspensionRacer.cpp"
#include "decomp/SuspensionSimple.cpp"
#include "decomp/EngineRacer.cpp"
#pragma clang diagnostic pop

// ---- The cars ----
struct CarValues {
  const char* name;
  float v[72];
  std::vector<float> lists[4];  // YAW_CONTROL, GEAR_RATIO, TORQUE, ENGINE_BRAKING
};
static const CarValues kCars[] = {
#include "cars.inc"
};
std::vector<MWCarTuning> aCarTunings;

static void LoadCars() {
  if (!aCarTunings.empty()) return;
  for (const CarValues& c : kCars) {
    MWCarTuning t{};
    const float* v = c.v;
    auto one = [&](float& f) { f = *v++; };
    auto two = [&](AxlePair& p) { one(p.Front), one(p.Rear); };
    auto many = [&](float* f, int n) { for (int i = 0; i < n; ++i) one(f[i]); };
    t.carName = c.name;
    two(t.BRAKE_LOCK), two(t.BRAKES), one(t.EBRAKE);
    one(t.AERO_CG), one(t.AERO_COEFFICIENT), one(t.DRAG_COEFFICIENT), one(t.FRONT_WEIGHT_BIAS), one(t.RENDER_MOTION);
    two(t.RIDE_HEIGHT), one(t.ROLL_CENTER), one(t.SHOCK_BLOWOUT), two(t.SHOCK_DIGRESSION), two(t.SHOCK_EXT_STIFFNESS);
    two(t.SHOCK_STIFFNESS), two(t.SHOCK_VALVING), two(t.SPRING_PROGRESSION), two(t.SPRING_STIFFNESS), two(t.SWAYBAR_STIFFNESS);
    two(t.TRAVEL), two(t.DYNAMIC_GRIP), two(t.GRIP_SCALE), two(t.STATIC_GRIP), one(t.STEERING), one(t.YAW_SPEED);
    many(t.DIFFERENTIAL, 3), many(t.GEAR_EFFICIENCY, 9), one(t.TORQUE_CONVERTER), one(t.TORQUE_SPLIT), one(t.CLUTCH_SLIP);
    one(t.OPTIMAL_SHIFT), one(t.SHIFT_SPEED), one(t.FINAL_GEAR), many(t.SPEED_LIMITER, 2), one(t.FLYWHEEL_MASS), one(t.MAX_RPM);
    one(t.RED_LINE), one(t.IDLE), one(t.LOW_BOOST), one(t.SPOOL_TIME_DOWN), one(t.VACUUM), one(t.SPOOL), one(t.SPOOL_TIME_UP);
    one(t.PSI), one(t.HIGH_BOOST), many(t.TENSOR_SCALE, 3);
    t.YAW_CONTROL = c.lists[0], t.GEAR_RATIO = c.lists[1], t.TORQUE = c.lists[2], t.ENGINE_BRAKING = c.lists[3];
    aCarTunings.push_back(std::move(t));
  }
}

// A record of a car's values (car_tuning; +16 the hash of its name, +12 the one it is under).
static int CarOfRecord(uint32_t record) {
  static std::vector<std::pair<uint32_t, int>> names;
  if (names.empty())
    for (size_t i = 0; i < aCarTunings.size(); ++i) names.push_back({rt::RecordHash(aCarTunings[i].carName.c_str()), int(i)});
  for (uint32_t r : {record, rt::Ld32(record + 12)})
    for (const auto& [hash, car] : names)
      if (r && rt::Ld32(r + 16) == hash) return car;
  return -1;
}

// Project Reformed's own tuning sliders (other meanings for the same five): its names for them aren't in the port, so they
// mean what the game says here too.
bool IsReformedTunings() { return false; }

// ---- What the plugin's code asks the game for (game.h) ----
PlayerSettings* IPlayer::GetSettings() {
  // Handling: stability control, which no menu switches off. The 360's game never fills it in (+42 of its settings), so
  // what it has there is left over from something else.
  static PlayerSettings on{1};
  return &on;
}

const VehicleCustomizations* IVehicle::GetCustomizations() {
  static VehicleCustomizations copy;
  const uint32_t at = Virtual(this, 63).word;
  if (!at) return nullptr;
  for (int slot = CARSLOTID_BRAKE_PACKAGE; slot <= CARSLOTID_TIRE_PACKAGE; ++slot) copy.InstalledParts[slot].kit_num = int(rt::Ld32(at + 52 + 8 * slot + 4));
  for (int i = 0; i < 32; ++i) copy.PhysicsTuning[i] = LdF(at + 2384 + 4 * i);
  return &copy;
}

// ---- The plugin's objects, by the game's ----
template <class T>
using HostBase = std::conditional_t<std::is_same_v<T, EngineRacer>, EngineRacer, ChassisMW>;  // (what a slot's pointer is to)
struct Slot {
  std::atomic<uint32_t> guest{0};
  void* host = nullptr;
  bool engine = false;
};
static Slot g_slots[256];
static std::mutex g_slotsLock;  // (for changes; looking one up doesn't take it)

static Slot* Find(uint32_t guest) {
  for (uint32_t i = 0, h = guest >> 4; i < 256; ++i) {
    Slot& s = g_slots[(h + i) & 255];
    const uint32_t g = s.guest.load(std::memory_order_acquire);
    if (g == guest) return &s;
    if (!g) return nullptr;
  }
  return nullptr;
}
static void Keep(uint32_t guest, void* host, bool engine) {
  std::lock_guard l(g_slotsLock);
  for (uint32_t i = 0, h = guest >> 4; i < 256; ++i) {
    Slot& s = g_slots[(h + i) & 255];
    if (s.guest.load(std::memory_order_relaxed) > 1) continue;
    s.host = host, s.engine = engine;
    s.guest.store(guest, std::memory_order_release);
    return;
  }
}
static void Delete(const Slot& s) {
  if (s.engine) delete static_cast<EngineRacer*>(s.host);
  else if (auto* c = static_cast<ChassisMW*>(s.host); c->mSimple) delete static_cast<SuspensionSimpleMW*>(c);
  else delete static_cast<SuspensionRacerMW*>(c);
}
static void Forget(uint32_t guest) {
  std::lock_guard l(g_slotsLock);
  Slot* s = Find(guest);
  if (!s) return;
  Slot old;
  old.host = s->host, old.engine = s->engine;
  s->guest.store(1, std::memory_order_release);  // (was one: those after it are still found)
  Delete(old);
}

// ---- The plugin's functions, as the game calls them ----
struct Reader {
  PPCContext& c;
  int place = 1, floats = 0;
  template <class T>
  T Get() {
    const PPCRegister* r[] = {&c.r3, &c.r4, &c.r5, &c.r6, &c.r7, &c.r8, &c.r9, &c.r10};
    const PPCRegister* f[] = {&c.f1, &c.f2, &c.f3, &c.f4};
    const int at = place++;
    if constexpr (std::is_floating_point_v<T>) return T(f[floats++]->f64);
    else if constexpr (std::is_same_v<T, bool>) return (r[at]->u32 & 0xFF) != 0;
    else if constexpr (std::is_same_v<T, Sim::Collision::Info>) return Sim::Collision::Info(r[at]->u32);
    else return T(r[at]->u32);
  }
};
template <class R, class F>
void Give(PPCContext& ctx, F&& call) {
  if constexpr (std::is_void_v<R>) call();
  else {
    const R r = call();
    if constexpr (std::is_floating_point_v<R>) ctx.f1.f64 = float(r);
    else ctx.r3.u64 = uint64_t(int64_t(r));
  }
}

template <class T>
struct Traits;
template <class R, class... A>
struct Traits<R (*)(uintptr_t, A...)> {  // of an interface: MWI*
  template <auto Fn>
  static void Run(PPCContext& ctx, void* host) {
    Reader in{ctx};
    std::tuple<A...> a{in.Get<A>()...};
    Give<R>(ctx, [&] { return std::apply([&](A... x) { return Fn(uintptr_t(host), x...); }, a); });
  }
};
template <class C, class R, class... A>
struct Traits<R (C::*)(A...)> {  // of the object itself
  template <auto Fn>
  static void Run(PPCContext& ctx, void* host) {
    Reader in{ctx};
    std::tuple<std::decay_t<A>...> a{in.Get<std::decay_t<A>>()...};
    Give<R>(ctx, [&] { return std::apply([&](auto&... x) { return (static_cast<C*>(static_cast<HostBase<C>*>(host))->*Fn)(x...); }, a); });
  }
};

// The object is `offset` before what the game calls.
template <auto Fn, int offset>
void Entry(PPCContext& __restrict ctx, uint8_t* base) {
  Slot* s = Find(ctx.r3.u32 - offset);
  if (!s) {
    ctx.r3.u64 = 0, ctx.f1.f64 = 0;
    return;
  }
  Call call(ctx, base);
  Traits<decltype(Fn)>::template Run<Fn>(ctx, s->host);
}

static void Nothing(PPCContext& __restrict, uint8_t*) {}

static void GetWheelCenterPos(PPCContext& __restrict ctx, uint8_t* base) {  // (r3: where to, r4: this, r5: the wheel)
  Slot* s = Find(ctx.r4.u32 - 80);
  if (!s) return;
  const uint32_t to = ctx.r3.u32;
  UMath::Vector3 v;
  {
    Call call(ctx, base);
    MWIChassis::GetWheelCenterPos(uintptr_t(s->host), &v, ctx.r5.u32);
  }
  StV3(to, v);
  ctx.r3.u64 = to;
}
static void GetPerfectLaunchRange(PPCContext& __restrict ctx, uint8_t* base) {
  Slot* s = Find(ctx.r3.u32 - 116);
  const uint32_t to = ctx.r4.u32;
  if (!s) return;
  float range = 0, f;
  {
    Call call(ctx, base);
    f = MWIRaceEngine::GetPerfectLaunchRange(uintptr_t(s->host), &range);
  }
  StF(to, range);
  ctx.f1.f64 = f;
}

// The driving aids (the game's own, not Most Wanted's) are off for the player's car, as the plugin has them.
static void AidsOff(IVehicle* vehicle) {
  for (int aid = 0; aid < 9; ++aid)
    if (Virtual(vehicle, 73, aid).word) Virtual(vehicle, 72, aid, 0);
}
// Desktop: PS_MW_TRACE=1: twice a second what each car on these physics does.
static bool Tracing() {
#ifdef __APPLE__
  return false;
#else
  static const bool on = getenv("PS_MW_TRACE") != nullptr;
  return on;
#endif
}
template <class T>
void Trace(T* car, float dT) {
  static std::map<uint32_t, float> since;
  float& at = since[car->mGuest];
  if ((at += dT) < 0.5f) return;
  at = 0;
  IVehicle* v = car->GetVehicle();
  IChassis* c = car->GetIChassis();
  const UMath::Vector3 p = *car->mRB->GetPosition(), up = *car->mRB->GetUpVector();
  char wheels[160] = {};
  for (int i = 0; i < 4; ++i)
    snprintf(wheels + strlen(wheels), sizeof wheels - strlen(wheels), " %.3f/%.2f/%.2f", car->mTires[i]->GetCompression(), c->GetWheelSlip(i), c->GetWheelRadius(i));
  float rpm = 0;
  if (car->mEngine) rpm = Virtual(car->mEngine, 1).f;
  PS_LOG("mods", "MW %s %08X t %.2f: %.1f mph gear %d rpm %.0f torque %.0f at %.1f %.1f %.1f up %.2f ground %d gas %.1f steer %.2f nos %.2f wheels%s", v->GetVehicleName().c_str(), car->mGuest,
         Sim::GetTime(), v->GetSpeed() * 2.23694f, car->mTransmission ? int(car->mTransmission->GetGear()) : -9, rpm,
         car->mTransmission ? car->mTransmission->GetDriveTorque() : 0.f, p.x, p.y, p.z, up.y, c->GetNumWheelsOnGround(), car->mInput ? car->mInput->GetControlGas() : -1.f, c->GetWheelSteer(0),
         car->mEngine ? Virtual(car->mEngine, 9).f : 0.f, wheels);
}
template <class T>
void Simulate(PPCContext& __restrict ctx, uint8_t* base) {
  Slot* s = Find(ctx.r3.u32);
  if (!s) return;
  const float dT = float(ctx.f1.f64);
  Call call(ctx, base);
  T* car = static_cast<T*>(static_cast<ChassisMW*>(s->host));
  if (car->GetOwner()->IsPlayer()) AidsOff(car->GetVehicle());
  car->OnTaskSimulate(dT);
  if (Tracing()) Trace(car, dT);
}
template <class T, int offset>
void BehaviorChange(PPCContext& __restrict ctx, uint8_t* base) {
  Slot* s = Find(ctx.r3.u32);
  if (!s) return;
  const uint32_t mechanic = rt::Ld32(ctx.r4.u32);
  Call call(ctx, base);
  if constexpr (std::is_same_v<T, EngineRacer>) static_cast<T*>(s->host)->OnBehaviorChange(mechanic);
  else static_cast<T*>(static_cast<ChassisMW*>(s->host))->OnBehaviorChange(mechanic);
}

// ---- The game's tables ----
struct Change {
  int entry;
  PPCFunc* function;
};
struct GameTable {
  int offset;      // in the object
  uint32_t table;  // the game's
  int entries;
  std::vector<Change> changes;
};
using Tables = std::vector<GameTable>;

#define CHASSIS(n, name) {n, &Entry<&MWIChassis::name, 80>}
#define ENGINE(n, name) {n, &Entry<&MWIEngine::name, 88>}
#define GEARBOX(n, name) {n, &Entry<&MWITransmission::name, 80>}
#define DAMAGE(n, name) {n, &Entry<&MWIEngineDamage::name, 124>}
#define INDUCTION(n, name) {n, &Entry<&MWIInductable::name, 100>}

// Not changed: 6, 7, 12, 23-25, what a wheel has of the road: the plugin's wheels are the game's (MWWheel.h).
static const std::vector<Change> kChassis = {
    CHASSIS(2, GetWheelTraction), CHASSIS(3, GetWheelSlipRatio), CHASSIS(4, GetDragBoost), CHASSIS(5, GetNumWheels), {8, &GetWheelCenterPos},
    CHASSIS(9, GetWheelTorque), CHASSIS(10, GetWheelBrakeTorque), CHASSIS(11, GetWheelLoad), CHASSIS(13, IsWheelOnGround), CHASSIS(14, GetCompression),
    CHASSIS(15, GetSuspensionMaxTravel), CHASSIS(16, GuessCompression), CHASSIS(17, ForceCompression), CHASSIS(18, DecompressShocks),
    CHASSIS(19, GetWheelSlip), CHASSIS(20, GetToleratedSlip), CHASSIS(21, GetWheelSkid), CHASSIS(22, GetWheelSlipAngle),
    CHASSIS(26, GetNumWheelsOnGround), CHASSIS(27, GetNumWheelsOnBand), CHASSIS(28, GetWheelAngularVelocity), CHASSIS(29, SetWheelAngularVelocity),
    CHASSIS(30, SetWheelMaxAngularVelocity), CHASSIS(31, GetWheelSteer), CHASSIS(32, CalculateFFBSteeringState), CHASSIS(33, GetSuspensionDigression),
    CHASSIS(34, GetWheelLateralForce), CHASSIS(35, GetRideHeight), CHASSIS(36, GetWheelRadius), CHASSIS(37, GetMaxSteering), CHASSIS(38, MatchSpeed),
    CHASSIS(39, GetDriveshaftTorqueEffect), CHASSIS(40, GetRenderMotion), CHASSIS(41, GetSteeringType), CHASSIS(42, GetWheelTorqueRatio),
    CHASSIS(43, GetWheelIdealTorque), CHASSIS(44, SetWheelRemoved), CHASSIS(45, SetWheelMaximumTorqueRatio), CHASSIS(46, IsAntiBrakeLockOn),
    CHASSIS(47, GetAntiBrakeLockLevel), CHASSIS(48, SetAntiBrakeLockLevel), CHASSIS(49, IsStabilityManagementOn), CHASSIS(50, GetStabilityManagementLevel),
    CHASSIS(51, SetStabilityManagementLevel), CHASSIS(52, IsDriftAsssistOn), CHASSIS(53, GetDriftAssistLevel), CHASSIS(54, SetDriftAssistLevel),
    CHASSIS(55, IsDriftGlueToRoadOn), CHASSIS(56, GetDriftGlueToRoadLevel), CHASSIS(57, SetDriftGlueToRoadLevel), CHASSIS(58, IsDriftDynamicBrakeOn),
    CHASSIS(59, GetDriftDynamicBrakeLevel), CHASSIS(60, SetDriftDynamicBrakeLevel), CHASSIS(61, IsDriftSpeedControlOn),
    CHASSIS(62, GetDriftSpeedControlLevel), CHASSIS(63, SetDriftSpeedControlLevel), CHASSIS(64, IsRacelineAssistOn), CHASSIS(65, GetRacelineAssistLevel),
    CHASSIS(66, SetRacelineAssistLevel), CHASSIS(67, IsBrakingAssistOn), CHASSIS(68, GetBrakingAssistLevel), CHASSIS(69, SetBrakingAssistLevel),
    CHASSIS(70, GetDragCoefficient), CHASSIS(71, GetDownCoefficient), CHASSIS(72, GetStaticGripForSpeed), CHASSIS(73, SetClutchKickExtraTireSpin),
    CHASSIS(74, GetWheelieAngle), CHASSIS(75, IsStaticResetCondition), CHASSIS(76, SetAICatchOverride), CHASSIS(77, GetSlipToGripImpactTime),
    CHASSIS(78, GetJumpTime), CHASSIS(79, GetTimeFromLanding), CHASSIS(80, IsCounterSteering)};

static const Tables kChassisHuman = {
    {0, 0x8213F888, 20,
     {{2, &Entry<&SuspensionRacerMW::Reset, 0>}, {6, &Simulate<SuspensionRacerMW>}, {7, &BehaviorChange<SuspensionRacerMW, 0>},
      {11, &Entry<&SuspensionRacerMW::CalculateUndersteerFactor, 0>}, {12, &Entry<&SuspensionRacerMW::CalculateOversteerFactor, 0>}}},
    {80, 0x8213F8E0, 81, kChassis},
    {936, 0x8213FA4C, 1, {{0, &Entry<&SuspensionRacerMW::OnCollision, 936>}}}};
static const Tables kChassisSimple = {
    {0, 0x8213FAA0, 16,
     {{2, &Entry<&SuspensionSimpleMW::Reset, 0>}, {6, &Simulate<SuspensionSimpleMW>}, {7, &BehaviorChange<SuspensionSimpleMW, 0>}}},
    {80, 0x8213FAE8, 81, kChassis},
    {936, 0x8213FC54, 1, {{0, &Entry<&SuspensionSimpleMW::OnCollision, 936>}}}};
static const Tables kEngineRacer = {
    {0, 0x821403B0, 48,
     {{2, &Entry<&EngineRacer::Reset, 0>}, {6, &Entry<&EngineRacer::OnTaskSimulate, 0>}, {7, &BehaviorChange<EngineRacer, 0>}}},
    {80, 0x82140478, 25,
     {GEARBOX(1, GetGear), GEARBOX(2, GetTopGear), GEARBOX(3, Shift), GEARBOX(4, IsClutchEngaged), GEARBOX(5, IsGearChanging), GEARBOX(6, IsReversing),
      GEARBOX(7, GetSpeedometer), GEARBOX(8, GetMaxSpeedometer), GEARBOX(9, GetDriveTorqueAtEngine), GEARBOX(10, GetDriveTorque),
      GEARBOX(11, GetEngineBrakingTorque), GEARBOX(12, GetShiftPoint), GEARBOX(13, GetShiftStatus), GEARBOX(14, GetShiftPotential),
      GEARBOX(15, DoClutchKick), GEARBOX(16, GetTorqueSplit), GEARBOX(17, GetTotalShiftTime), GEARBOX(18, GetClutchState),
      GEARBOX(19, GetTimeUntilTransition), GEARBOX(20, GetClutchPosition), GEARBOX(21, GetClutchGrind), GEARBOX(22, SetTransmissionOverride),
      GEARBOX(23, GetTransmissionOverride), GEARBOX(24, GetPerfectLaunchError)}},
    {88, 0x821404E0, 26,
     {ENGINE(1, GetRPM), ENGINE(2, GetEngineBogRPM), ENGINE(3, GetRedline), ENGINE(4, GetMaxRPM), ENGINE(5, GetMinRPM), ENGINE(6, GetPeakTorqueRPM),
      ENGINE(7, GetTorqueRatio), ENGINE(8, MatchSpeed), ENGINE(9, GetNOSCapacity), ENGINE(10, SetNOSCapacity), ENGINE(11, IsNOSEngaged),
      ENGINE(12, GetNOSFlowRate), ENGINE(13, GetNOSBoost), ENGINE(14, HasNOS), ENGINE(15, CanUseNOS), ENGINE(16, ChargeNOS),
      ENGINE(17, GetMaxHorsePower), ENGINE(18, GetMinHorsePower), ENGINE(19, GetHorsePower), ENGINE(20, GetThrottle), ENGINE(21, IsTractionControlOn),
      ENGINE(22, GetTractionControlLevel), ENGINE(23, SetTractionControlLevel), ENGINE(24, GetEngineTemperature), ENGINE(25, GetPeakTorque)}},
    {96, 0x82140548, 2, {{1, &Nothing}}},  // (its values have changed)
    {100, 0x82140550, 11,
     {INDUCTION(1, GetInductionType), INDUCTION(2, GetSpool), INDUCTION(3, GetCurrentPSI), INDUCTION(4, GetMaxPSI), INDUCTION(5, HasBlowoffValve),
      INDUCTION(6, HasBypassValve), INDUCTION(7, GetRelativeTorqueGain), INDUCTION(8, GetBypassPosition), INDUCTION(9, IsBlowoffOpened),
      INDUCTION(10, IsWastegateOpened)}},
    {108, 0x8214057C, 2, {{1, &Entry<&MWITiptronic::SportShift, 108>}}},
    {116, 0x82140584, 2, {{1, &GetPerfectLaunchRange}}},
    {124, 0x8214058C, 6, {DAMAGE(1, IsBlown), DAMAGE(2, Blow), DAMAGE(3, Sabotage), DAMAGE(4, IsSabotaged), DAMAGE(5, Repair)}}};

// Ours need addresses in the game's code to be called by: ones inside a long function of the C library, where none begins.
constexpr uint32_t kAddresses = 0x82EE5254, kAddressesEnd = 0x82EE5250 + 700 * 4;
static uint32_t g_copies[3][8];  // our copies of the tables, this session
static std::mutex g_tablesLock;

static bool MakeTables(uint8_t* base) {
  static PPCFunc* first;
  std::lock_guard l(g_tablesLock);
  if (first && rt::FunctionSlot(base, kAddresses) == first) return true;  // (a new session's memory doesn't have them)
  for (Slot& s : g_slots) {
    if (s.guest.load() > 1) Delete(s);
    s.guest = 0;
  }
  for (const PPCFuncMapping* m = rt::kGuestBuild.functions; m->host; ++m)
    if (m->guest >= kAddresses && m->guest < kAddressesEnd) return false;
  uint32_t address = kAddresses, memory = rt::Alloc(rt::Region::System, 0x1000);
  if (!memory) return false;
  const Tables* all[] = {&kChassisHuman, &kChassisSimple, &kEngineRacer};
  for (int k = 0; k < 3; ++k)
    for (size_t i = 0; i < all[k]->size(); ++i) {
      const GameTable& t = (*all[k])[i];
      rt::St32(memory, rt::Ld32(t.table - 4));  // (what class it is)
      memory += 4;
      g_copies[k][i] = memory;
      for (int e = 0; e < t.entries; ++e) rt::St32(memory + 4 * e, rt::Ld32(t.table + 4 * e));
      for (const Change& c : t.changes) {
        rt::FunctionSlot(base, address) = c.function;
        rt::St32(memory + 4 * c.entry, address);
        address += 4;
      }
      memory += 4 * t.entries;
    }
  first = rt::FunctionSlot(base, kAddresses);
  return true;
}

// ---- Which cars ----
// A vehicle (PVehicle): +280 its class, +332 its driver's. Its interface IVehicle is at +184.
static bool Tracing();
static bool Applies(uint32_t vehicle, uint8_t* base, PPCContext& ctx, std::string* name = nullptr) {
  if (!g_on) return false;
  const uint32_t driver = rt::Ld32(vehicle + 332);
  if (Tracing()) PS_LOG("mods", "MW Physics: vehicle %08X driver %u class %08X (car %08X, helicopter %08X)", vehicle, driver, rt::Ld32(vehicle + 280), rt::Ld32(0x832D75E4), rt::Ld32(0x832D75E8));
  if (driver != DRIVER_HUMAN && !(g_rivals && driver == DRIVER_RACER) && !(g_police && driver == DRIVER_COP)) return false;
  if (rt::Ld32(vehicle + 280) == rt::Ld32(0x832D75E8)) return false;  // a helicopter
  Call call(ctx, base);
  const std::string car = At<IVehicle>(vehicle + 184)->GetVehicleName();
  if (name) *name = car;
  if (GetCarTuning(car) >= 0 || GetCarTuning(car + "_top") >= 0) return true;
  static std::set<std::string> said;
  if (said.insert(car).second) PS_LOG("mods", "MW Physics: nothing for '%s', which keeps the game's own", car.c_str());
  return false;
}

template <class T>
void TakeOver(PPCContext& ctx, uint8_t* base, uint32_t object, int kind, const Tables& tables) {
  if (!object) return;
  const PPCContext saved = ctx;
  std::string car;
  const uint32_t vehicle = rt::Ld32(object + 64);
  if (vehicle && Applies(vehicle - 184, base, ctx, &car) && MakeTables(base)) {
    T* host = new T();
    host->mGuest = object;
    Keep(object, static_cast<HostBase<T>*>(host), kind == 2);
    for (size_t i = 0; i < tables.size(); ++i) {
      if (rt::Ld32(object + tables[i].offset) != tables[i].table)
        PS_LOG("mods", "MW Physics: the object at %08X has %08X at +%d", object, rt::Ld32(object + tables[i].offset), tables[i].offset);
      rt::St32(object + tables[i].offset, g_copies[kind][i]);
    }
    Call call(ctx, base);
    if constexpr (!std::is_same_v<T, EngineRacer>) host->mSimple = kind == 1;
    host->Create();
    PS_LOG("mods", "MW Physics: %s of '%s', driver %u", kind == 2 ? "engine" : kind ? "simple chassis" : "chassis", car.c_str(), rt::Ld32(vehicle - 184 + 332));
    if (Tracing() && kind != 2) {
      const VehicleCustomizations* c = host->GetVehicle()->GetCustomizations();
      if (c)
        PS_LOG("mods", "  kits: brakes %d drivetrain %d engine %d induction %d nitrous %d suspension %d tyres %d; sliders %g %g %g %g %g", c->InstalledParts[0x67].kit_num,
               c->InstalledParts[0x68].kit_num, c->InstalledParts[0x69].kit_num, c->InstalledParts[0x6A].kit_num, c->InstalledParts[0x6D].kit_num,
               c->InstalledParts[0x6E].kit_num, c->InstalledParts[0x70].kit_num, c->PhysicsTuning[0], c->PhysicsTuning[1], c->PhysicsTuning[2], c->PhysicsTuning[3], c->PhysicsTuning[4]);
    }
  }
  const auto fpscr = ctx.fpscr;
  ctx = saved;
  ctx.fpscr = fpscr;
}

}  // namespace mw

namespace rt {
bool MwPhysicsIsOn() { return mw::g_on; }
void SetMwPhysics(bool on, bool rivals, bool police, bool revLimiter) {
  mw::g_on = on, mw::g_rivals = rivals, mw::g_police = police, mw::bRevLimiter = revLimiter;
  if (on) {
    mw::LoadCars();
    PS_LOG("mods", "MW Physics: on%s%s, rev limiter %s", rivals ? ", rivals too" : "", police ? ", police too" : "", revLimiter ? "on" : "off");
  }
}
}  // namespace rt

// ---- Hooks ----
void ProStreetPart(PPCContext& ctx, uint8_t* base, uint32_t answer, uint32_t vehicle, uint32_t mechanic);
void ProStreetMade(PPCContext& __restrict ctx, uint8_t* base, bool engine);
void ProStreetGone(uint32_t object, bool engine);
void ProStreetVehicle(PPCContext& ctx, uint8_t* base, uint32_t vehicle);
// Which part a vehicle gets (r3: the answer, a name's hash, r4: the vehicle, r5: which kind of part).
PPC_FUNC_IMPL(__imp__sub_826847D0);
PPC_FUNC(sub_826847D0) {
  const uint32_t answer = ctx.r3.u32, vehicle = ctx.r4.u32, mechanic = rt::Ld32(ctx.r5.u32);
  __imp__sub_826847D0(ctx, base);
  ProStreetPart(ctx, base, answer, vehicle, mechanic);
  const bool engine = mechanic == mw::BEHAVIOR_MECHANIC_ENGINE.Hash(), chassis = mechanic == mw::BEHAVIOR_MECHANIC_SUSPENSION.Hash();
  if (!mw::g_on || (!engine && !chassis)) return;
  const auto r3 = ctx.r3;
  if (mw::Applies(vehicle, base, ctx)) {
    constexpr uint32_t kEngineRacer = 0xB2809518, kChassisHuman = 0x8E5ADA27, kChassisSimple = 0x4914C11B;
    // (the simple one only for the player: the computer's drivers can't steer with it)
    const bool simple = rt::Ld32(answer) == kChassisSimple && rt::Ld32(vehicle + 332) == mw::DRIVER_HUMAN;
    rt::St32(answer, engine ? kEngineRacer : simple ? kChassisSimple : kChassisHuman);
  }
  ctx.r3 = r3;
}

// The constructors.
PPC_FUNC_IMPL(__imp__sub_826E5DB8);
PPC_FUNC(sub_826E5DB8) {
  __imp__sub_826E5DB8(ctx, base);
  ProStreetMade(ctx, base, false);
  mw::TakeOver<mw::SuspensionRacerMW>(ctx, base, ctx.r3.u32, 0, mw::kChassisHuman);
}
PPC_FUNC_IMPL(__imp__sub_826EE648);
PPC_FUNC(sub_826EE648) {
  __imp__sub_826EE648(ctx, base);
  mw::TakeOver<mw::SuspensionSimpleMW>(ctx, base, ctx.r3.u32, 1, mw::kChassisSimple);
}
PPC_FUNC_IMPL(__imp__sub_826FDED8);
PPC_FUNC(sub_826FDED8) {
  __imp__sub_826FDED8(ctx, base);
  ProStreetMade(ctx, base, true);
  mw::TakeOver<mw::EngineRacer>(ctx, base, ctx.r3.u32, 2, mw::kEngineRacer);
}
// And the destructors.
#define FORGET(function, gone)              \
  PPC_FUNC_IMPL(__imp__##function);         \
  PPC_FUNC(function) {                      \
    if (mw::g_on) mw::Forget(ctx.r3.u32);   \
    gone;                                   \
    __imp__##function(ctx, base);           \
  }
FORGET(sub_826E6418, ProStreetGone(ctx.r3.u32, false))
FORGET(sub_826EE8A0, )
FORGET(sub_826FDF80, ProStreetGone(ctx.r3.u32, true))

// A vehicle is made: how hard it is to turn over and around (TENSOR_SCALE, the first of its car's values) is Most Wanted's,
// for all who drive one of these cars, as the plugin has it: in the record by the car's name and those right under it.
PPC_FUNC_IMPL(__imp__sub_82684B60);
PPC_FUNC(sub_82684B60) {
  ProStreetVehicle(ctx, base, ctx.r3.u32);
  if (mw::g_on) {
    const PPCContext saved = ctx;
    const uint32_t vehicle = ctx.r3.u32;
    {
      mw::Call call(ctx, base);
      const uint32_t attributes = rt::Ld32(vehicle + 208), record = call.Scratch(16);
      const uint32_t key = attributes ? mw::Guest(0x82272150, attributes, 0xF1E1032Au, 0).word : 0;
      if (key) {
        const uint32_t collection = rt::Ld32(mw::Guest(0x82275838, record, key, 0).word), layout = rt::Ld32(record + 4);
        const int found = collection ? mw::CarOfRecord(collection) : -1;
        if (layout && found >= 0) {
          if (mw::Tracing()) {
            PS_LOG("mods", "MW Physics: '%s' tensor %g %g %g -> %g %g %g", mw::aCarTunings[found].carName.c_str(), mw::LdF(layout), mw::LdF(layout + 4), mw::LdF(layout + 8),
                   mw::aCarTunings[found].TENSOR_SCALE[0], mw::aCarTunings[found].TENSOR_SCALE[1], mw::aCarTunings[found].TENSOR_SCALE[2]);
          }
          for (int i = 0; i < 3; ++i) mw::StF(layout + 4 * i, mw::aCarTunings[found].TENSOR_SCALE[i]);
        }
        if (collection) mw::Guest(0x82270518, collection, 0);
      }
    }
    const auto fpscr = ctx.fpscr;
    ctx = saved;
    ctx.fpscr = fpscr;
  }
  __imp__sub_82684B60(ctx, base);
}
