using CSGOFeel.Movement;
using System.Numerics;
int assertions = 0;
void Check(bool condition, string name) { if (!condition) throw new Exception(name); ++assertions; }
bool Stop(bool alive=true, bool ground=true, bool walk=true, bool input=true, bool moving=false, bool jump=false, float x=250, float y=0)
    => MovementPolicy.ShouldStop(alive,ground,walk,input,moving,jump,x,y);
Check(Stop(), "released grounded movement stops immediately");
Check(!Stop(moving:true), "held movement preserved");
Check(!Stop(ground:false), "air velocity preserved");
Check(!Stop(jump:true), "jump preserved");
Check(!Stop(walk:false), "ladder/noclip preserved");
Check(!Stop(alive:false), "dead player ignored");
Check(!Stop(input:false), "unknown input fails closed");
Check(!Stop(x:float.NaN), "NaN rejected");
Check(!Stop(x:float.PositiveInfinity), "infinity rejected");
Check(!Stop(x:0), "stationary player not rewritten");
Check(!Stop(x:500), "high external impulse preserved");
for (int i=1;i<=350;i++) {
 Check(Stop(x:i), "release speed " + i);
 Check(!Stop(moving:true,x:i), "held speed " + i);
}
// ---------- CS:GO movement model: the numbers a feel mod has to reproduce ----------
static float H(Vector3 v) => MathF.Sqrt(v.X * v.X + v.Y * v.Y);

MoveParams gp = MoveParams.Csgo;
const float dt = 1f / 64f;
var still = new MoveCommand { ForwardMove = 0f, SideMove = 0f, YawDegrees = 0f };

// 1) ground acceleration 0 -> max speed
MoveState acc = new() { OnGround = true };
var run = new MoveCommand { ForwardMove = 450f, YawDegrees = 0f };
int accTicks = 0;
while (H(acc.Velocity) < 249.9f && accTicks < 640) { CsgoMovement.StepWithGround(ref acc, run, gp, dt); accTicks++; }
float accelTime = accTicks * dt;
Check(gp.Accelerate == 5.5f && gp.Friction == 5.2f && gp.MaxSpeed == 250f, "CS:GO constants loaded");
Check(accelTime > 0.35f && accelTime < 0.95f, "0->250 u/s ground accel lands near half a second, got " + accelTime.ToString("F2"));
Check(H(acc.Velocity) <= 250.01f, "ground speed never exceeds weapon max speed");

// 2) stopping from full run (friction 5.2, stopspeed 80)
MoveState stop = new() { OnGround = true, Velocity = new Vector3(250f, 0f, 0f) };
int stopTicks = 0;
while (H(stop.Velocity) > 0.01f && stopTicks < 640) { CsgoMovement.StepWithGround(ref stop, still, gp, dt); stopTicks++; }
float stopTime = stopTicks * dt;
float stopDist = MathF.Sqrt(stop.Position.X * stop.Position.X + stop.Position.Y * stop.Position.Y);
Check(stopTime > 0.30f && stopTime < 0.55f, "stop from 250 u/s takes ~0.4s, got " + stopTime.ToString("F2"));
Check(stopDist > 34f && stopDist < 46f, "stop distance from 250 u/s is ~40 u, got " + stopDist.ToString("F1"));

// 3) jump: 57 u apex, symmetric 0.755 s airtime (sv_jump_impulse 301.993 / sv_gravity 800)
MoveState jump = new() { OnGround = true };
float apex = 0f; int airTicks = 0; bool left = false;
for (int i = 0; i < 200; i++)
{
    var c = new MoveCommand { ForwardMove = 0f, YawDegrees = 0f, JumpDown = i == 0 };
    CsgoMovement.StepWithGround(ref jump, c, gp, dt);
    if (!jump.OnGround) { left = true; airTicks++; apex = MathF.Max(apex, jump.Position.Z); }
    else if (left) break;
}
float airTime = airTicks * dt;
Check(apex > 55f && apex < 58.5f, "jump apex ~57 u, got " + apex.ToString("F1"));
Check(airTime > 0.70f && airTime < 0.82f, "jump airtime ~0.75 s, got " + airTime.ToString("F3"));

// 4) one air-strafe tick at full speed: 30 u/s perpendicular is added, speed grows
MoveState air = new() { OnGround = false, Velocity = new Vector3(250f, 0f, 0f) };
var strafe = new MoveCommand { ForwardMove = 0f, SideMove = 450f, YawDegrees = 0f };
float before = H(air.Velocity);
CsgoMovement.StepWithGround(ref air, strafe, gp, dt);
float added = MathF.Abs(air.Velocity.Y);
Check(MathF.Abs(added - 30f) < 0.05f, "air accel adds the 30 u/s cap, got " + added.ToString("F2"));
Check(H(air.Velocity) > before + 1.5f, "air strafe increases total speed");

// 5) bunnyhop: sv_enablebunnyhopping 0 crops the hop start at the weapon max speed
MoveState capOn = new() { OnGround = true, Velocity = new Vector3(400f, 0f, 0f) };
CsgoMovement.StepWithGround(ref capOn, new MoveCommand { YawDegrees = 0f, JumpDown = true }, gp, dt);
Check(H(capOn.Velocity) <= 250.01f, "bhop disabled: hop start cropped to 250, got " + H(capOn.Velocity).ToString("F1"));

var noCap = MoveParams.Csgo; noCap.EnableBunnyhop = true;
MoveState capOff = new() { OnGround = true, Velocity = new Vector3(400f, 0f, 0f) };
CsgoMovement.StepWithGround(ref capOff, new MoveCommand { YawDegrees = 0f, JumpDown = true }, noCap, dt);
Check(H(capOff.Velocity) > 399f, "bhop enabled: 400 u/s survives the hop, got " + H(capOff.Velocity).ToString("F1"));

Console.WriteLine($"[movement] accel {accelTime:F2}s | stop {stopTime:F2}s / {stopDist:F1}u | " +
    $"jump apex {apex:F1}u air {airTime:F3}s | airstrafe +{added:F1}u/s | bhop crop 400->{H(capOn.Velocity):F0}");

Console.WriteLine($"PASS: {assertions} assertions. Engine latency NOT measured.");
