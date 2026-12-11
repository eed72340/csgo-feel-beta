using System.Numerics;

namespace CSGOFeel.Movement;

// Reference implementation of one Source / CS:GO player movement tick.
//
// The order below mirrors CGameMovement::FullWalkMove in the public Source SDK
// 2013 (src/game/shared/gamemovement.cpp), which the CS:GO branch derives from:
//
//   1 StartGravity        v.z -= gravity * dt * 0.5
//   2 CheckJumpButton     only on a button edge, only while grounded
//   3 if grounded         v.z = 0 ; Friction()
//   4 if grounded         WalkMove()  -> Accelerate()      (sv_accelerate)
//     else                AirMove()   -> AirAccelerate()   (cap 30 u/s)
//   5 CategorizePosition  (engine trace; here a ground plane or the caller)
//   6 FinishGravity       v.z -= gravity * dt * 0.5
//   7 if grounded         v.z = 0
//
// Constants are the shipped CS:GO values. The SDK itself only differs in the
// jump impulse (SDK: sqrt(2*g*45) = 268.33 for a 45 u jump; CS:GO:
// sv_jump_impulse 301.993377 -> 57.0 u) and in exposing the air speed cap as
// sv_air_max_wishspeed instead of the hard-coded GetAirSpeedCap() == 30.
public sealed class MoveParams
{
    public float Gravity = 800f;             // sv_gravity
    public float Accelerate = 5.5f;          // sv_accelerate
    public float AirAccelerate = 12f;        // sv_airaccelerate
    public float AirSpeedCap = 30f;          // sv_air_max_wishspeed (SDK: 30)
    public float Friction = 5.2f;            // sv_friction
    public float StopSpeed = 80f;            // sv_stopspeed
    public float MaxSpeed = 250f;            // weapon "max player speed"
    public float JumpImpulse = 301.993377f;  // sv_jump_impulse
    public float MaxVelocity = 3500f;        // sv_maxvelocity
    public float SurfaceFriction = 1f;       // m_surfaceFriction (1 = default)
    public bool EnableBunnyhop;              // sv_enablebunnyhopping, default 0

    public static MoveParams Csgo => new();

    public MoveParams Clone() => (MoveParams)MemberwiseClone();
}

public struct MoveCommand
{
    // Both are usercmd units: forward/side move are clamped to +-450 in Source.
    public float ForwardMove;
    public float SideMove;
    public float YawDegrees;   // Source yaw: 0 = +X, +Y is to the player's left
    public bool JumpDown;      // IN_JUMP this tick
}

public struct MoveState
{
    public Vector3 Position;   // world units; only integrated by StepWithGround
    public Vector3 Velocity;   // world units per second
    public bool OnGround;
    public bool JumpHeld;      // IN_JUMP in the previous tick (m_nOldButtons)
    public bool LandedThisTick;
    public float LandSpeed;    // horizontal speed at the landing tick
}

public static class CsgoMovement
{
    const float kMaxDt = 0.25f;

    // One tick without world collision. The caller owns OnGround (from its own
    // trace) and the position; this is what a server plugin or a client
    // prediction step would call.
    public static bool StepTick(ref MoveState st, in MoveCommand cmd, MoveParams p, float dt)
    {
        if (dt <= 0f || dt > kMaxDt) throw new ArgumentOutOfRangeException(nameof(dt));

        // 1. StartGravity
        st.Velocity.Z -= p.Gravity * dt * 0.5f;

        // 2. CheckJumpButton
        bool jumped = false;
        if (cmd.JumpDown && !st.JumpHeld && st.OnGround)
        {
            jumped = TryJump(ref st, p);
        }
        st.JumpHeld = cmd.JumpDown;

        // 3. ground friction (AirMove has no friction in Source)
        if (st.OnGround)
        {
            st.Velocity.Z = 0f;
            Friction(ref st, p, dt);
        }

        ClampVelocity(ref st, p);

        // 4. ground or air acceleration
        if (st.OnGround) WalkMove(ref st, cmd, p, dt);
        else AirMove(ref st, cmd, p, dt);

        // 6. FinishGravity
        st.Velocity.Z -= p.Gravity * dt * 0.5f;

        // 7. standing on ground kills residual vertical speed
        if (st.OnGround) st.Velocity.Z = 0f;

        ClampVelocity(ref st, p);
        return jumped;
    }

    // StepTick plus a flat y = 0 ground plane and position integration. Useful
    // for the lab and for tests; a real integration replaces the plane with the
    // engine's trace result.
    public static bool StepWithGround(ref MoveState st, in MoveCommand cmd, MoveParams p, float dt)
    {
        bool wasGrounded = st.OnGround;
        bool jumped = StepTick(ref st, cmd, p, dt);

        // Source is Z-up: the ground plane lives at Position.Z, the walkable
        // plane is XY.
        st.Position += st.Velocity * dt;
        if (st.Position.Z <= 0f)
        {
            if (!wasGrounded && st.Velocity.Z < 0f)
            {
                st.LandedThisTick = true;
                st.LandSpeed = new Vector2(st.Velocity.X, st.Velocity.Y).Length();
            }
            st.Position.Z = 0f;
            if (st.Velocity.Z < 0f) st.Velocity.Z = 0f;
            st.OnGround = true;
        }
        else
        {
            st.OnGround = false;
            st.LandedThisTick = false;
        }
        return jumped;
    }

    static bool TryJump(ref MoveState st, MoveParams p)
    {
        if (p.EnableBunnyhop == false)
        {
            // CS:GO with sv_enablebunnyhopping 0 crops horizontal speed at the
            // weapon max speed when the jump starts, so chained hops cannot
            // accumulate speed.
            float speed = new Vector2(st.Velocity.X, st.Velocity.Y).Length();
            if (speed > p.MaxSpeed && speed > 0f)
            {
                float k = p.MaxSpeed / speed;
                st.Velocity.X *= k;
                st.Velocity.Y *= k;
            }
        }
        st.OnGround = false;
        st.Velocity.Z = p.JumpImpulse;
        return true;
    }

    static void Friction(ref MoveState st, MoveParams p, float dt)
    {
        float speed = st.Velocity.Length();
        if (speed < 0.1f) return;

        float drop = 0f;
        if (st.OnGround)
        {
            float control = speed < p.StopSpeed ? p.StopSpeed : speed;
            drop += control * p.Friction * p.SurfaceFriction * dt;
        }

        float newspeed = speed - drop;
        if (newspeed < 0f) newspeed = 0f;
        if (newspeed != speed) st.Velocity *= newspeed / speed;
    }

    static void WalkMove(ref MoveState st, in MoveCommand cmd, MoveParams p, float dt)
    {
        WishDir(in cmd, out Vector3 wishdir, out float wishspeed, p.MaxSpeed);
        st.Velocity.Z = 0f;
        Accelerate(ref st, wishdir, wishspeed, p.Accelerate, p, dt);
        st.Velocity.Z = 0f;

        // Source drops sub-unit ground speed entirely (CGameMovement::WalkMove).
        if (st.Velocity.Length() < 1f) st.Velocity = Vector3.Zero;
    }

    static void AirMove(ref MoveState st, in MoveCommand cmd, MoveParams p, float dt)
    {
        WishDir(in cmd, out Vector3 wishdir, out float wishspeed, p.MaxSpeed);
        AirAccelerate(ref st, wishdir, wishspeed, p.AirAccelerate, p, dt);
    }

    static void WishDir(in MoveCommand cmd, out Vector3 wishdir, out float wishspeed, float maxSpeed)
    {
        float yaw = cmd.YawDegrees * (MathF.PI / 180f);
        float cy = MathF.Cos(yaw), sy = MathF.Sin(yaw);
        Vector3 forward = new(cy, sy, 0f);
        Vector3 right = new(sy, -cy, 0f);   // Source: +Y is left, right = (sin, -cos)

        Vector3 wishvel = forward * cmd.ForwardMove + right * cmd.SideMove;
        wishvel.Z = 0f;

        wishspeed = wishvel.Length();
        if (wishspeed > 1e-6f)
        {
            wishdir = wishvel / wishspeed;
            if (wishspeed > maxSpeed)
            {
                wishspeed = maxSpeed;
                wishdir = wishvel / wishvel.Length();
            }
        }
        else
        {
            wishdir = Vector3.Zero;
            wishspeed = 0f;
        }
    }

    static void Accelerate(ref MoveState st, Vector3 wishdir, float wishspeed, float accel,
        MoveParams p, float dt)
    {
        if (wishspeed <= 0f) return;

        float currentspeed = Vector3.Dot(st.Velocity, wishdir);
        float addspeed = wishspeed - currentspeed;
        if (addspeed <= 0f) return;

        float accelspeed = accel * dt * wishspeed * p.SurfaceFriction;
        if (accelspeed > addspeed) accelspeed = addspeed;

        st.Velocity += wishdir * accelspeed;
    }

    static void AirAccelerate(ref MoveState st, Vector3 wishdir, float wishspeed, float accel,
        MoveParams p, float dt)
    {
        if (wishspeed <= 0f) return;

        // Source caps only the projection used for the check, not wishspeed:
        // accelspeed still uses the full wishspeed.
        float wishspd = wishspeed;
        if (wishspd > p.AirSpeedCap) wishspd = p.AirSpeedCap;

        float currentspeed = Vector3.Dot(st.Velocity, wishdir);
        float addspeed = wishspd - currentspeed;
        if (addspeed <= 0f) return;

        float accelspeed = accel * wishspeed * dt * p.SurfaceFriction;
        if (accelspeed > addspeed) accelspeed = addspeed;

        st.Velocity += wishdir * accelspeed;
    }

    static void ClampVelocity(ref MoveState st, MoveParams p)
    {
        float speed = st.Velocity.Length();
        if (speed > p.MaxVelocity && speed > 0f) st.Velocity *= p.MaxVelocity / speed;
    }
}
