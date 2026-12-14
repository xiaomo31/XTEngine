#pragma once

#include <cstdint>
#include <string>

#include "engine/core/math.h"
#include "engine/ecs/entity.h"

namespace engine::ecs {

struct TagComponent {
    std::string name = "Entity";
};

struct TransformComponent {
    Vec3 position{0.0f, 0.0f, 0.0f};
    Quat rotation{0.0f, 0.0f, 0.0f, 1.0f};
    Vec3 scale{1.0f, 1.0f, 1.0f};

    Mat4 localMatrix = Mat4::Identity();
    Mat4 worldMatrix = Mat4::Identity();
    Mat4 prevWorldMatrix = Mat4::Identity();
    bool dirty = true;
    bool hasPrevSnapshot = false;

    void SetPosition(const Vec3& p) noexcept {
        position = p;
        dirty = true;
    }
    void SetRotation(const Quat& r) noexcept {
        rotation = r;
        dirty = true;
    }
    void SetScale(const Vec3& s) noexcept {
        scale = s;
        dirty = true;
    }
    void SetUniformScale(float s) noexcept {
        scale = {s, s, s};
        dirty = true;
    }
    void MarkDirty() noexcept { dirty = true; }
    void SnapshotPrevious() noexcept {
        prevWorldMatrix = worldMatrix;
        hasPrevSnapshot = true;
    }
};

struct HierarchyComponent {
    EntityId parent = kInvalidEntity;
    EntityId firstChild = kInvalidEntity;
    EntityId nextSibling = kInvalidEntity;
    EntityId prevSibling = kInvalidEntity;
    uint32_t depth = 0u;
};

// Built-in dynamic primitive catalog IDs synced with SceneRenderer dynamic entity pool
enum class PrimitiveMesh : uint32_t {
    Cube = 0u,
    Sphere = 1u,
    Cylinder = 2u,
    Plane = 3u,
    Count = 4u,
};

struct MeshRendererComponent {
    uint32_t meshId = static_cast<uint32_t>(PrimitiveMesh::Sphere);
    uint32_t materialSlot = 0u;
    float color[4] = {0.85f, 0.88f, 0.92f, 1.0f};
    float localBoundingRadius = 1.0f;
    bool visible = true;
    bool dirty = true;
    // E2: Optional VFS mesh asset path (e.g. "assets://assets/models/pbr_showcase.glb").
    // While streaming asynchronously, RenderSceneBridge displays placeholderMeshId seamlessly.
    std::string meshAssetPath;
    uint32_t placeholderMeshId = static_cast<uint32_t>(PrimitiveMesh::Cube);
};

struct LightComponent {
    enum class Kind : uint32_t { Point = 0u, Spot = 1u };
    Kind kind = Kind::Point;
    float color[3] = {1.0f, 0.92f, 0.78f};
    float intensity = 10.0f;
    float range = 16.0f;
    float innerConeDeg = 22.0f;
    float outerConeDeg = 38.0f;
    bool enabled = true;
};

struct CameraComponent {
    float fovYDeg = 60.0f;
    float nearZ = 0.15f;
    float farZ = 280.0f;
    float yawRad = 0.0f;
    float pitchRad = -0.22f;
    bool primary = true;
};

struct AtmosphereComponent {
    bool enabled = true;
    bool cloudsEnabled = true;
    float sunAzimuthDeg = 180.0f;
    float sunElevationDeg = 6.0f;
    float cloudCoverage = 0.56f;
    float cloudDensity = 1.20f;
    float cloudWindSpeed = 0.75f;
    bool timeOfDayCycle = false;
    float timeOfDaySpeed = 4.0f;
    bool dirty = true;
};

struct OceanComponent {
    bool enabled = true;
    float waterLevel = -0.35f;
    float windSpeed = 14.5f;
    float choppiness = 1.35f;
    float waveAmplitude = 1.20f;
    float turbidity = 1.05f;
    bool dirty = true;
};

// --- E4: Physics, Collision, M23 Ocean Buoyancy & Kinematic Character Controller ---

enum class BodyMotionType : uint8_t {
    Static = 0u,
    Dynamic = 1u,
    Kinematic = 2u,
};

struct RigidBodyComponent {
    BodyMotionType motionType = BodyMotionType::Dynamic;
    float mass = 1.0f;
    float linearDamping = 0.04f;
    float angularDamping = 0.08f;
    float restitution = 0.12f;
    float friction = 0.58f;
    float gravityScale = 1.0f;
    bool lockRotation = false;
    bool allowSleep = true;

    // Runtime dynamic state (serialized so PIE & scene snapshots restore identically)
    Vec3 linearVelocity{0.0f, 0.0f, 0.0f};
    Vec3 angularVelocity{0.0f, 0.0f, 0.0f};
    Vec3 accumulatedForce{0.0f, 0.0f, 0.0f};
    Vec3 accumulatedTorque{0.0f, 0.0f, 0.0f};
    float sleepTimer = 0.0f;
    bool sleeping = false;

    void AddForce(const Vec3& f) noexcept {
        accumulatedForce += f;
        sleeping = false;
        sleepTimer = 0.0f;
    }

    void AddForceAtPoint(const Vec3& f, const Vec3& worldPoint, const Vec3& com) noexcept {
        accumulatedForce += f;
        accumulatedTorque += Cross(worldPoint - com, f);
        sleeping = false;
        sleepTimer = 0.0f;
    }

    void AddImpulse(const Vec3& imp) noexcept {
        if (motionType == BodyMotionType::Dynamic && mass > 1e-6f) {
            linearVelocity += imp * (1.0f / mass);
            sleeping = false;
            sleepTimer = 0.0f;
        }
    }

    void WakeUp() noexcept {
        sleeping = false;
        sleepTimer = 0.0f;
    }
};

enum class ColliderShape : uint8_t {
    Box = 0u,
    Sphere = 1u,
    Capsule = 2u,
    StaticMesh = 3u,
    HeightField = 4u,
};

struct ColliderComponent {
    ColliderShape shape = ColliderShape::Box;
    Vec3 halfExtents{0.57735f, 0.57735f, 0.57735f};  // Local half-extents (before Transform::scale)
    float radius = 0.50f;                             // Local Sphere / Capsule radius
    float halfHeight = 0.50f;                         // Local Capsule cylinder half-height
    Vec3 offset{0.0f, 0.0f, 0.0f};                    // Local offset in entity space
    bool isTrigger = false;
    uint32_t collisionLayer = 1u;
    uint32_t collisionMask = 0xFFFFFFFFu;
};

struct BuoyancyPoint {
    Vec3 localOffset{0.0f, 0.0f, 0.0f};  // Local sample offset (scaled by Transform::scale)
    float radius = 0.42f;                // Effective spherical hull radius at sample point
};

struct BuoyancyComponent {
    static constexpr uint32_t kMaxPoints = 8u;

    bool enabled = true;
    float waterDensity = 1025.0f;       // Seawater density (kg/m^3)
    float volumeScale = 1.0f;           // Buoyancy lift multiplier
    float linearWaterDrag = 2.6f;       // Linear fluid drag when submerged
    float angularWaterDrag = 3.2f;      // Angular fluid drag when submerged
    float waveHorizontalPush = 0.35f;   // Horizontal wave surge coupling
    uint32_t pointCount = 4u;
    BuoyancyPoint points[kMaxPoints] = {
        {{-0.45f, -0.22f, -0.45f}, 0.42f},
        {{0.45f, -0.22f, -0.45f}, 0.42f},
        {{0.45f, -0.22f, 0.45f}, 0.42f},
        {{-0.45f, -0.22f, 0.45f}, 0.42f},
        {},
        {},
        {},
        {},
    };

    // Runtime read-only telemetry updated by PhysicsWorld::Step
    float lastSubmersionRatio = 0.0f;
    float lastWaveHeight = 0.0f;
};

struct CharacterControllerComponent {
    float radius = 0.36f;
    float halfHeight = 0.48f;           // Total height = 2*halfHeight + 2*radius = 1.68 m
    float maxSlopeAngleDeg = 46.0f;     // Steepest walkable ground angle
    float stepHeight = 0.38f;           // Automatic step-up clearance (stairs / ledges)
    float moveSpeed = 4.6f;
    float sprintMultiplier = 1.60f;
    float jumpSpeed = 6.2f;
    float gravity = 18.0f;
    float swimBuoyancyAccel = 24.0f;    // Upward acceleration when swimming in FFT ocean

    // Gameplay input per fixed tick
    Vec3 desiredMoveDir{0.0f, 0.0f, 0.0f};
    bool sprint = false;
    bool jumpRequested = false;

    // Runtime controller state
    Vec3 velocity{0.0f, 0.0f, 0.0f};
    bool isGrounded = false;
    bool isSwimming = false;
    Vec3 groundNormal{0.0f, 1.0f, 0.0f};
};

// --- E5: Animation State Machine, Blend Trees, Layered Bone Masks & Post-Process IK ---

struct AnimatorComponent {
    bool enabled = true;
    bool driveFromKcc = true;         // Automatically sync speed/grounded/swimming from KCC
    float speedParam = 0.0f;          // 1D BlendTree locomotion speed [0..8 m/s]
    float strafeParam = 0.0f;         // Optional 2D BlendTree lateral parameter [-1..1]
    float playbackSpeed = 1.0f;
    float upperBodyWaveWeight = 0.0f; // Masked upper-body overlay target weight [0..1]

    bool enableFootIk = true;         // Physics Raycast 2-Bone Foot Placement IK
    float footIkWeight = 1.0f;
    bool enableLookAtIk = true;       // Head LookAt IK toward lookAtTarget
    float lookAtWeight = 0.72f;
    Vec3 lookAtTarget{0.0f, 2.5f, 10.0f};

    // Runtime read-only telemetry updated by AnimationSystem
    std::string activeStateName = "Locomotion";
    bool isTransitioning = false;
    float leftFootIkOffsetY = 0.0f;
    float rightFootIkOffsetY = 0.0f;
    float pelvisIkDropY = 0.0f;
    uint32_t totalEventsFired = 0u;
    std::string lastEventName;
};

// Binds an ECS child entity's local transform to a skeleton bone evaluated by its parent Animator
struct BoneAttachmentComponent {
    std::string boneName;
    Vec3 localOffset{0.0f, 0.0f, 0.0f};  // Optional offset in bone-local space (e.g. limb midpoint)
};

// --- E6: 3D Spatial Audio Engine Components ---

struct AudioSourceComponent {
    std::string clipName = "BuoyBell";
    uint8_t bus = 2u;          // 0=Master, 1=Ambient, 2=Sfx, 3=Voice
    float volume = 0.75f;
    float pitch = 1.0f;
    bool looping = true;
    bool playOnStart = true;
    bool spatialize = true;
    float minDistance = 2.0f;
    float maxDistance = 38.0f;
    float rolloff = 1.0f;
    float dopplerScale = 1.0f;
    bool muted = false;

    // Runtime read-only telemetry updated by AudioEngine::SyncWorld
    bool isPlaying = false;
    uint32_t activeVoiceId = 0u;
    float lastDistance = 0.0f;
    float lastPan = 0.0f;
};

struct AudioListenerComponent {
    bool active = true;
    float masterGain = 1.0f;
};

// --- E7: Data-Driven Gameplay Script Behavior Component (Hot-Reload Persistent State) ---

struct ScriptBehaviorComponent {
    std::string scriptClass = "HarborBeaconPulse";
    bool enabled = true;
    float paramA = 1.8f;      // Primary gameplay knob (speed / frequency)
    float paramB = 0.35f;     // Secondary gameplay knob (amplitude / intensity)
    float paramC = 0.0f;      // Tertiary gameplay knob (phase / threshold)
    std::string customData;   // Arbitrary user payload preserved across .so reloads

    // Persistent gameplay runtime state (serialized to JSON across C++ .so hot-reloads & PIE)
    float elapsedTime = 0.0f;
    uint32_t tickCount = 0u;
    int32_t stateTag = 0;
    float stateValue = 0.0f;
};

// --- E9 / M24: GPU Compute Particle Emitter & Weather Precipitation Component ---

struct ParticleEmitterComponent {
    bool active = true;
    float spawnRatePerSec = 90.0f;
    uint32_t pendingBurstCount = 0u;
    float minLife = 0.65f;
    float maxLife = 1.65f;
    Vec3 initialVelocity{0.0f, 2.8f, 0.0f};
    float velocitySpread = 1.35f;
    Vec3 spawnHalfExtents{0.35f, 0.12f, 0.35f};
    float gravityScale = 0.85f;
    float drag = 0.45f;
    float sizeStart = 0.09f;
    float sizeEnd = 0.24f;
    float colorStart[4] = {0.92f, 0.96f, 1.0f, 0.82f};
    float colorEnd[4] = {0.72f, 0.88f, 1.0f, 0.0f};
    float softDepthFade = 0.35f;
    float stretchScale = 1.0f;
    bool additiveBlend = false;
    bool velocityStretch = false;
    bool oceanBounce = false;
    bool cameraAnchored = false;

    // Runtime fractional spawn accumulator (not serialized)
    float spawnAccumulator = 0.0f;
};

// --- E10 / M25: Procedural CDLOD Island Terrain + GPU Wind-Swaying Foliage Component ---

struct TerrainComponent {
    bool enabled = true;
    uint32_t seed = 2026u;
    uint32_t gridResolution = 257u;
    float worldSizeXZ = 160.0f;
    float heightScale = 14.0f;
    float foliageDensity = 0.68f;
    bool generateCollider = true;

    // Runtime dirty flag (not serialized; forces heightfield regeneration & zero-WaitIdle GPU upload)
    bool dirty = true;
};

// --- E11: AI Navigation (NavMesh + A* + Funnel + RVO), Behavior Tree & 3D Boids Flock ---

struct NavAgentComponent {
    bool enabled = true;
    float radius = 0.36f;
    float height = 1.65f;
    float maxSpeed = 3.2f;
    float stoppingDistance = 0.65f;
    float avoidanceRadius = 0.65f;
    Vec3 targetPosition{0.0f, 0.0f, 0.0f};
    bool hasTarget = false;
    bool patrolEnabled = false;
    uint32_t patrolIndex = 0u;

    // Runtime read-only telemetry updated by AiSystem
    bool hasValidPath = false;
    uint32_t pathWaypointCount = 0u;
    std::string btStateName = "Idle";
};

struct BoidAgentComponent {
    bool enabled = true;
    uint32_t flockId = 0u;
    float minSpeed = 4.2f;
    float maxSpeed = 8.4f;
    float neighborRadius = 6.5f;
    float separationRadius = 2.1f;
    float separationWeight = 2.4f;
    float alignmentWeight = 1.15f;
    float cohesionWeight = 0.95f;
    Vec3 homeCenter{-8.0f, 9.5f, -6.0f};
    float homeRadius = 24.0f;
    float minAltitude = 4.2f;
    float maxAltitude = 16.5f;

    // Persistent flight state (serialized so PIE snapshots restore smoothly)
    Vec3 velocity{4.8f, 0.0f, 1.2f};
    float wingPhase = 0.0f;
};

// --- E12: Hierarchical Prefab Instance & Reflection-Driven Property Overrides (ENG-C-14) ---

struct PrefabInstanceComponent {
    std::string prefabVfsPath;     // e.g. "assets://prefabs/harbor_lantern.prefab.json"
    uint32_t prefabNodeIndex = 0u; // Node index inside the .prefab.json hierarchy (0 = root)
    std::string overridesJson = "{}"; // Minimal JSON diff: {"ComponentName":{"field":value,...}}
};

// --- E14 / M27: Interactive Shallow-Water Wake Sources & Screen-Space Projected Decals ---

struct WaterWakeSourceComponent {
    float radius = 1.2f;              // World-space wake disturbance radius (meters)
    float strength = 1.0f;            // Wave impulse strength
    float foamIntensity = 0.85f;      // Wake foam trail weight
    float minSpeedThreshold = 0.25f;  // Minimum horizontal speed (m/s) before full Kelvin wake
    bool active = true;

    // Runtime-only velocity estimator for kinematic/animated entities (not serialized)
    Vec3 prevWorldPos{0.0f, 0.0f, 0.0f};
    bool hasPrevPos = false;
};

enum class DecalType : uint8_t {
    WetFootprint = 0u,
    DockPuddle = 1u,
    RockMoss = 2u,
    GlowingRune = 3u,
};

struct DecalComponent {
    DecalType type = DecalType::WetFootprint;
    Vec3 extents{0.35f, 0.25f, 0.45f};               // OBB projection half-extents (meters)
    float tintColor[4] = {0.15f, 0.12f, 0.10f, 0.72f};  // RGBA tint & base opacity
    float lifetimeSec = 18.0f;                       // <= 0 means permanent decal
    float fadeOutSec = 3.0f;                         // Smooth fade duration before expiry
    float roughnessOverride = 0.22f;                 // Glossy wet-sand / puddle look
    bool active = true;

    // Persistent runtime age (serialized for lossless PIE snapshots)
    float ageSec = 0.0f;
};

// --- E17: Rigid-Body Joint Constraints & XPBD Multi-Core Wind-Driven Cloth (ENG-C-19) ---

enum class JointType : uint8_t {
    Distance = 0u,
    BallSocket = 1u,
    Hinge = 2u,
    Spring = 3u,
};

struct JointComponent {
    JointType type = JointType::Distance;
    // Partner entity: resolved via connectedEntity or connectedEntityName (empty => pinned to world space!)
    EntityId connectedEntity = kInvalidEntity;
    std::string connectedEntityName;
    Vec3 localAnchorA{0.0f, 0.0f, 0.0f};
    Vec3 localAnchorB{0.0f, 0.0f, 0.0f};
    Vec3 localAxisA{0.0f, 1.0f, 0.0f};  // Hinge axis in body A local space
    Vec3 localAxisB{0.0f, 1.0f, 0.0f};  // Hinge axis in body B local space
    float restLength = 1.0f;
    float compliance = 0.0005f;         // XPBD compliance (0 = infinitely stiff)
    float stiffness = 45.0f;            // Hooke spring stiffness (N/m) for JointType::Spring
    float damping = 3.5f;               // Spring velocity damping
    float breakForce = 0.0f;            // > 0: auto-breaks when applied force exceeds threshold
    bool collideConnected = false;
    bool enabled = true;

    // Persistent runtime state (serialized cleanly for PIE & SaveGame)
    bool broken = false;
    float lastAppliedForce = 0.0f;
};

struct ClothComponent {
    uint32_t gridWidth = 9u;            // Columns (clamped [2..32])
    uint32_t gridHeight = 11u;          // Rows (clamped [2..32])
    float sizeWidth = 2.2f;             // Physical width (meters)
    float sizeHeight = 3.2f;            // Physical height (meters)
    float stretchCompliance = 0.0002f;  // Structural XPBD stretch compliance
    float bendCompliance = 0.04f;       // Cross-cell / diagonal bending compliance
    float windLiftDrag = 1.0f;          // Aerodynamic wind & boat-velocity coupling factor
    float damping = 0.015f;             // Per-substep velocity damping
    float gravityScale = 0.85f;
    // bit0=top edge, bit1=left edge (mast), bit2=top corners, bit3=bottom edge, bit4=bottom corners
    uint32_t pinMask = 0x1u;
    uint32_t substeps = 4u;
    // Optional local-space mast/pole capsule anti-penetration collider
    bool enableCapsuleCollider = false;
    Vec3 capsuleStart{0.0f, -1.6f, 0.0f};
    Vec3 capsuleEnd{0.0f, 1.6f, 0.0f};
    float capsuleRadius = 0.14f;
    // Rendering appearance
    uint32_t materialSlot = 0u;
    float color[4] = {0.96f, 0.94f, 0.88f, 1.0f};
    bool active = true;

    // Runtime dirty flag (rebuilds grid topology & GPU mesh range when dimensions change)
    bool dirty = true;
};

// --- E18: LAN Multiplayer ECS Replication Identity Component (ENG-C-20) ---

struct NetworkIdentityComponent {
    uint32_t netId = 0u;              // Stable cross-peer entity ID (0 = unassigned, auto-assigned by Host)
    uint32_t ownerPeerId = 0u;        // 0 = Authoritative Host, 1..N = owning client peer
    uint32_t replicateRateHz = 20u;   // Snapshot replication frequency (1..60 Hz)
    bool interpolateRemote = true;    // 100ms remote interpolation buffer on non-owning peers
    bool replicateTransform = true;   // Replicate TransformComponent (quantized delta)
    bool replicateReflected = true;   // Replicate Light/ScriptBehavior/MeshRenderer via ReflectionRegistry delta
    std::string archetypeTag;         // Semantic tag for remote spawning ("player", "boat", "lantern", "prop")
};

}  // namespace engine::ecs
