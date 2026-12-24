// What UndercoverMWPhysics' code (decomp/) uses of the game, over the 360 game's own objects.
//
// An interface of the game (IRigidBody and so on) is a pointer to the game's object in guest memory, never something of
// ours: its methods call the object's own table, whose order is the PC version's. Vectors come back as copies.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <numbers>
#include <string>
#include <vector>

#include "../guest_build.h"
#include "../rt.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace mw {

inline float LdF(uint32_t a) {
  const uint32_t v = rt::Ld32(a);
  float f;
  memcpy(&f, &v, 4);
  return f;
}
inline void StF(uint32_t a, float f) {
  uint32_t v;
  memcpy(&v, &f, 4);
  rt::St32(a, v);
}

namespace UMath {
struct Vector2 {
  float x = 0, y = 0;
  Vector2() = default;
  Vector2(float a, float b) : x(a), y(b) {}
};
struct Vector4;
struct Vector3 {
  float x = 0, y = 0, z = 0;
  Vector3() = default;
  Vector3(float a, float b, float c) : x(a), y(b), z(c) {}
  Vector3(const Vector4& v);
  float length() const { return std::sqrt(x * x + y * y + z * z); }
  Vector3 operator*(float s) const { return {x * s, y * s, z * s}; }
  Vector3& operator*=(float s) { return x *= s, y *= s, z *= s, *this; }
};
struct Vector4 {
  float x = 0, y = 0, z = 0, w = 0;
  Vector4() = default;
  Vector4(float a, float b, float c, float d) : x(a), y(b), z(c), w(d) {}
};
inline Vector3::Vector3(const Vector4& v) : x(v.x), y(v.y), z(v.z) {}
struct Matrix4 {
  Vector4 x, y, z, p;
};
}  // namespace UMath
using bVector2 = UMath::Vector2;

inline UMath::Vector3 LdV3(uint32_t a) { return {LdF(a), LdF(a + 4), LdF(a + 8)}; }
inline void StV3(uint32_t a, const UMath::Vector3& v) { StF(a, v.x), StF(a + 4, v.y), StF(a + 8, v.z); }

// ---- Calls into the game ----
// Only from inside a call of the game's (Call), with its registers.
struct Call {
  static thread_local Call* now;
  static constexpr uint32_t kFrame = 640, kScratch = 256;  // of the game's stack; from kScratch on for what is passed by pointer
  PPCContext& ctx;
  uint8_t* base;
  Call* before;
  uint32_t r1;
  uint64_t lr;
  uint32_t used = 0;
  Call(PPCContext& c, uint8_t* b) : ctx(c), base(b), before(now), r1(c.r1.u32), lr(c.lr) {
    ctx.r1.u64 = r1 - kFrame;
    rt::St32(ctx.r1.u32, r1);
    now = this;
  }
  ~Call() {
    ctx.r1.u64 = r1;
    ctx.lr = lr;
    now = before;
  }
  uint32_t Scratch(uint32_t size) {  // guest memory, good until it comes round again
    size = (size + 15) & ~15u;
    if (used + size > kFrame - kScratch) used = 0;
    const uint32_t at = ctx.r1.u32 + kScratch + used;
    used += size;
    return at;
  }
};

struct Args {  // each takes its general register's place, as the 360 passes them
  PPCContext& c;
  int place = 0, floats = 0;
  void Word(uint64_t v) {
    PPCRegister* r[] = {&c.r3, &c.r4, &c.r5, &c.r6, &c.r7, &c.r8, &c.r9, &c.r10};
    if (place < 8) r[place]->u64 = v;
    else rt::St32(c.r1.u32 + 20 + 8 * place, uint32_t(v));  // (the ninth at +84)
    ++place;
  }
  void Float(float f) {
    PPCRegister* r[] = {&c.f1, &c.f2, &c.f3, &c.f4};
    r[floats++]->f64 = f;
    ++place;
  }
  void Add(float f) { Float(f); }
  void Add(bool b) { Word(b); }
  void Add(int v) { Word(uint64_t(int64_t(v))); }
  void Add(uint32_t v) { Word(v); }
  void Add(const UMath::Vector3* v) {
    const uint32_t at = Call::now->Scratch(16);
    StV3(at, *v);
    Word(at);
  }
};

struct Result {
  uint32_t word;
  float f;
  bool yes() const { return (word & 0xFF) != 0; }
};
template <class... A>
Result Guest(uint32_t function, A... a) {
  Call& c = *Call::now;
  Args args{c.ctx};
  (args.Add(a), ...);
  rt::FunctionSlot(c.base, function)(c.ctx, c.base);
  return {c.ctx.r3.u32, float(c.ctx.f1.f64)};
}
template <class... A>
Result Virtual(const void* object, int entry, A... a) {
  const uint32_t at = rt::GuestAddr(object);
  return Guest(rt::Ld32(rt::Ld32(at) + 4 * entry), at, a...);
}

inline const UMath::Vector3* Keep(const UMath::Vector3& v) {
  static thread_local UMath::Vector3 kept[64];
  static thread_local unsigned next;
  UMath::Vector3& k = kept[next++ % 64];
  k = v;
  return &k;
}

// ---- The game's interfaces ----
struct WCollider;
struct VehicleCustomizations {  // (what is used of it)
  struct { int kit_num; } InstalledParts[0x73];
  float PhysicsTuning[32];
  enum { NITROUS = 0, TIRES = 4 };
};
enum {
  CARSLOTID_BRAKE_PACKAGE = 0x67, CARSLOTID_DRIVETRAIN_PACKAGE, CARSLOTID_ENGINE_PACKAGE, CARSLOTID_FORCED_INDUCTION_PACKAGE,
  CARSLOTID_NITROUS_PACKAGE = 0x6D, CARSLOTID_SUSPENSION_PACKAGE, CARSLOTID_TIRE_PACKAGE = 0x70
};
enum DriverClass { DRIVER_HUMAN = 0, DRIVER_TRAFFIC, DRIVER_COP, DRIVER_RACER, DRIVER_NONE, DRIVER_NIS, DRIVER_REMOTE };
enum DriverStyle { STYLE_RACING = 0, STYLE_DRAG = 1 };
enum GearID { G_REVERSE = 0, G_NEUTRAL = 1, G_FIRST = 2 };
enum ShiftStatus { SHIFT_STATUS_NONE = 0, SHIFT_STATUS_NORMAL = 1 };
enum ShiftPotential {
  SHIFT_POTENTIAL_NONE = 0, SHIFT_POTENTIAL_DOWN, SHIFT_POTENTIAL_UP, SHIFT_POTENTIAL_GOOD, SHIFT_POTENTIAL_PERFECT, SHIFT_POTENTIAL_MISS
};
enum ClutchState { CLUTCH_STATE_ENGAGED = 0, CLUTCH_STATE_DISENGAGED, CLUTCH_STATE_UPSHIFT, CLUTCH_STATE_DOWNSHIFT };
enum eTransmissionOverride { OVERRIDE_NONE = 0, OVERRIDE_MANUAL, OVERRIDE_MANUAL_CLUTCH, OVERRIDE_AUTOMATIC };
constexpr int TIRE_DAMAGE_BLOWN = 2;

struct IRigidBody {
  static constexpr uint32_t kKey = 0x821E2EB8;
  float GetMass() { return Virtual(this, 6).f; }
  const UMath::Vector3* Vec(int entry) { return Keep(LdV3(Virtual(this, entry).word)); }
  const UMath::Vector3* GetPosition() { return Vec(8); }
  const UMath::Vector3* GetLinearVelocity() { return Vec(9); }
  const UMath::Vector3* GetAngularVelocity() { return Vec(10); }
  float GetSpeed() { return Virtual(this, 11).f; }
  const UMath::Vector3* GetForwardVector() { return Vec(13); }
  const UMath::Vector3* GetRightVector() { return Vec(14); }
  const UMath::Vector3* GetUpVector() { return Vec(15); }
  UMath::Matrix4 GetTransform() {
    const uint32_t at = Virtual(this, 16).word;
    UMath::Matrix4 m;
    for (int i = 0; i < 16; ++i) (&m.x.x)[i] = LdF(at + 4 * i);
    return m;
  }
  void Out(int entry, UMath::Vector3* v) {
    const uint32_t at = Call::now->Scratch(16);
    Virtual(this, entry, at);
    *v = LdV3(at);
  }
  void GetDimension(UMath::Vector3* v) { Out(19, v); }
  void SetLinearVelocity(const UMath::Vector3* v) { Virtual(this, 23, v); }
  void SetAngularVelocity(const UMath::Vector3* v) { Virtual(this, 24, v); }
  void ModifyYPos(float y) { Virtual(this, 30, y); }
  void Resolve(const UMath::Vector3* force, const UMath::Vector3* torque) { Virtual(this, 32, force, torque); }
  void ResolveForce(const UMath::Vector3* force, const UMath::Vector3* at) { Virtual(this, 33, force, at); }
  void _ResolveForce(const UMath::Vector3* force) { Virtual(this, 34, force); }
  void _ResolveTorque(const UMath::Vector3* torque) { Virtual(this, 36, torque); }
  const UMath::Vector3* GetForce() { return Vec(37); }
  const UMath::Vector3* GetTorque() { return Vec(38); }
  void OverrideCOG(const UMath::Vector3* v) { Virtual(this, 43, v); }
  void ConvertWorldToLocal(UMath::Vector3* v, bool translate) {
    const uint32_t at = Call::now->Scratch(16);
    StV3(at, *v);
    Virtual(this, 45, at, translate);
    *v = LdV3(at);
  }
  void SetCenterOfGravity(const UMath::Vector3* v) { Virtual(this, 46, v); }
  const UMath::Vector3* GetCenterOfGravity() { return Vec(47); }
  void SetInertiaTensor(const UMath::Vector3* v) { Virtual(this, 48, v); }
  void GetInertiaTensor(UMath::Vector3* v) { Out(49, v); }
  void Damp(float scale) {  // (the plugin writes through the pointers it is given)
    for (int entry : {9, 10, 37, 38}) {
      const uint32_t at = Virtual(this, entry).word;
      StV3(at, LdV3(at) * scale);
    }
  }
};

struct ICollisionBody {
  static constexpr uint32_t kKey = 0x821E31E0;
  bool HasHadCollision() { return Virtual(this, 11).yes(); }
  bool IsInGroundContact() { return Virtual(this, 18).yes(); }
  const UMath::Vector3* GetGroundNormal() { return Keep(LdV3(Virtual(this, 19).word)); }
  float GetHeightAboveGround() { return Virtual(this, 20).f; }
  const WCollider* GetWCollider() {
    const uint32_t at = Virtual(this, 23).word;
    return at ? reinterpret_cast<const WCollider*>(rt::Host(at)) : nullptr;
  }
};

struct ISteeringWheel {
  enum SteeringType { kGamePad = 0, kWheelSpeedSensitive = 1, kWheelSpeedInsensitive = 2 };
  bool IsConnected() { return Virtual(this, 3).yes(); }
  SteeringType GetSteeringType() { return SteeringType(Virtual(this, 5).word); }
};

template <class T>
T* At(uint32_t a) {
  return a ? reinterpret_cast<T*>(rt::Host(a)) : nullptr;
}

struct PlayerSettings {
  uint8_t Handling;
};
struct IPlayer {
  PlayerSettings* GetSettings();
  ISteeringWheel* GetSteeringDevice() { return At<ISteeringWheel>(Virtual(this, 17).word); }
  bool InGameBreaker() { return Virtual(this, 18).yes(); }
  bool CanRechargeNOS() { return Virtual(this, 19).yes(); }
  void ChargeGameBreaker(float f) { Virtual(this, 21, f); }
};

struct ISimable {
  static constexpr uint32_t kLookUp = 0x824F1668;
  IPlayer* GetPlayer() { return At<IPlayer>(Virtual(this, 8).word); }
  bool IsPlayer() { return Virtual(this, 9).yes(); }
  uint32_t GetOwnerHandle() { return Virtual(this, 13).word; }
  template <class T>
  bool QueryInterface(T** out) {
    *out = At<T>(Guest(kLookUp, rt::Ld32(rt::GuestAddr(this) + 4), T::kKey).word);
    return *out != nullptr;
  }
};

struct IVehicle {
  static constexpr uint32_t kKey = 0x821E7AD8;
  bool IsStaging() { return Virtual(this, 9).yes(); }
  float GetPerfectLaunch() { return Virtual(this, 11).f; }
  DriverStyle GetDriverStyle() { return DriverStyle(Virtual(this, 13).word); }
  uint32_t GetVehicleClass() { return rt::Ld32(Virtual(this, 24).word); }
  std::string GetVehicleName() {
#ifndef __APPLE__  // desktop: PS_MW_CAR=<name>: the player's car has that one's values
    if (static const char* const other = getenv("PS_MW_CAR"); other && GetDriverClass() == DRIVER_HUMAN) return other;
#endif
    const uint32_t at = Virtual(this, 26).word;
    const char* s = at ? reinterpret_cast<const char*>(rt::Host(at)) : "";
    std::string name(s, strnlen(s, 64));
    if (name.size() > 3 && name.ends_with("_ai")) name.resize(name.size() - 3);  // (Project Reformed's rivals: the same cars)
    return name;
  }
  DriverClass GetDriverClass() { return DriverClass(Virtual(this, 31).word); }
  bool IsDestroyed() { return Virtual(this, 42).yes(); }
  float GetSpeed() { return Virtual(this, 47).f; }
  float GetAbsoluteSpeed() { return Virtual(this, 50).f; }
  const VehicleCustomizations* GetCustomizations();  // (a copy)
};

struct IInput {
  static constexpr uint32_t kKey = 0x821E3AC8;
  float GetControlBrake() { return Virtual(this, 2).f; }
  float GetControlGas() { return Virtual(this, 3).f; }
  float GetControlSteering() { return Virtual(this, 4).f; }
  bool GetControlNOS() { return Virtual(this, 7).yes(); }
  float GetControlHandBrake() { return Virtual(this, 8).f; }
  bool IsAutomaticShift() { return Virtual(this, 20).yes(); }
};
struct IHumanAI {
  static constexpr uint32_t kKey = 0x82208830;
  bool IsPlayerSteering() { return Virtual(this, 1).yes(); }
};
struct ISpikeable {
  static constexpr uint32_t kKey = 0x8221C588;
  int GetTireDamage(unsigned wheel) { return int(Virtual(this, 1, wheel).word); }
};
struct IEngine {
  static constexpr uint32_t kKey = 0x821E7780;
  float GetNOSBoost() { return Virtual(this, 13).f; }
};
struct ITransmission {
  static constexpr uint32_t kKey = 0x821E37A0;
  GearID GetGear() { return GearID(Virtual(this, 1).word); }
  float GetMaxSpeedometer() { return Virtual(this, 8).f; }
  float GetDriveTorque() { return Virtual(this, 10).f; }
};
struct IEngineDamage {
  static constexpr uint32_t kKey = 0x8234F270;
  bool IsBlown() { return Virtual(this, 1).yes(); }
};
struct IChassis {
  static constexpr uint32_t kKey = 0x821E7918;
  unsigned GetNumWheels() { return Virtual(this, 5).word; }
  bool IsWheelOnGround(unsigned i) { return Virtual(this, 13, i).yes(); }
  float GetWheelSlip(unsigned i) { return Virtual(this, 19, i).f; }
  float GetWheelSkid(unsigned i) { return Virtual(this, 21, i).f; }
  int GetNumWheelsOnGround() { return int(Virtual(this, 26).word); }
  float GetWheelAngularVelocity(int i) { return Virtual(this, 28, i).f; }
  void SetWheelAngularVelocity(int i, float w) { Virtual(this, 29, i, w); }
  float GetWheelSteer(unsigned i) { return Virtual(this, 31, i).f; }
  float GetWheelRadius(unsigned i) { return Virtual(this, 36, i).f; }
  float GetDownCoefficient() { return Virtual(this, 71).f; }
};

// ---- Behaviors ----
struct Mechanic {
  uint32_t at;  // where the game has its hash
  uint32_t Hash() const { return rt::Ld32(at); }
};
constexpr Mechanic BEHAVIOR_MECHANIC_AI{0x832D779C}, BEHAVIOR_MECHANIC_RIGIDBODY{0x832D7778}, BEHAVIOR_MECHANIC_SUSPENSION{0x832D7888},
    BEHAVIOR_MECHANIC_ENGINE{0x832D762C}, BEHAVIOR_MECHANIC_DAMAGE{0x832D7840};

struct VehicleBehavior {
  uint32_t mGuest = 0;  // the game's own object, whose place this one takes
  ISimable* GetOwner() const { return At<ISimable>(rt::Ld32(mGuest + 44)); }
  IVehicle* GetVehicle() const { return At<IVehicle>(rt::Ld32(mGuest + 64)); }
};

namespace Attrib::Gen {
struct AxlePair {
  float Front = 0, Rear = 0;
  float At(int i) const { return i ? Rear : Front; }
  float& At(int i) { return i ? Rear : Front; }
};
struct car_tuning {  // a car's record; the fields that are used
  struct Layout {
    float TENSOR_SCALE[3], WHEEL_BASE, FRONT_AXLE, MASS;
    AxlePair TRACK_WIDTH, SECTION_WIDTH, RIM_SIZE, ASPECT_RATIO;
  } layout{};
  const Layout* GetLayout() const { return &layout; }
  void Read(uint32_t at) {
    auto pair = [&](uint32_t offset) { return AxlePair{LdF(at + offset), LdF(at + offset + 4)}; };
    for (int i = 0; i < 3; ++i) layout.TENSOR_SCALE[i] = LdF(at + 4 * i);
    layout.TRACK_WIDTH = pair(2580), layout.SECTION_WIDTH = pair(2620), layout.RIM_SIZE = pair(2628), layout.ASPECT_RATIO = pair(2676);
    layout.WHEEL_BASE = LdF(at + 2688), layout.MASS = LdF(at + 2816), layout.FRONT_AXLE = LdF(at + 2844);
  }
};
}  // namespace Attrib::Gen
using Attrib::Gen::AxlePair;

namespace Physics {
struct Tunings {
  enum Path { STEERING, HANDLING, BRAKES, RIDEHEIGHT, AERODYNAMICS, NOS, INDUCTION, MAX_TUNINGS };
  float Value[MAX_TUNINGS];
};
}  // namespace Physics

namespace Sim {
inline float GetTime() { return LdF(0x8327A1E8); }
namespace Collision {
struct Info {
  enum CollisionType { NONE, OBJECT, WORLD, GROUND };
  UMath::Vector3 position, normal, closingVel, objAVel;
  int type;
  bool objAImmobile, objBImmobile;
  uint32_t objB;
  float impulseA, impulseB;
  explicit Info(uint32_t at)
      : position(LdV3(at)), normal(LdV3(at + 16)), closingVel(LdV3(at + 32)), objAVel(LdV3(at + 80)), type(int(rt::Ld32(at + 28) >> 29)),
        objAImmobile((rt::Ld32(at + 28) & 0x10000000) != 0), objBImmobile((rt::Ld32(at + 28) & 0x04000000) != 0), objB(rt::Ld32(at + 76)),
        impulseA(LdF(at + 92)), impulseB(LdF(at + 108)) {}
};
}  // namespace Collision
}  // namespace Sim

struct TableBase {
  int NumEntries;
  float MinArg, MaxArg, IndexMultiplier;
  TableBase(int num, float min, float max) : NumEntries(num), MinArg(min), MaxArg(max), IndexMultiplier((num - 1) / (max - min)) {}
};
struct Table : TableBase {
  const float* pTable;
  Table(const float* table, int num, float min, float max) : TableBase(num, min, max), pTable(table) {}
  float GetValue(float input);
};

}  // namespace mw
