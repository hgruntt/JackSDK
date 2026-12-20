//=====================================================================================//
//
// Purpose: Blender-style 3D Transform Gizmo (Translate / Rotate / Scale) for BlackJack
//          Supports gizmo handle dragging AND modal G/R/S + X/Y/Z (+ Shift plane lock)
//          Works with both entities and brushes (preserves clipped brush geometry).
//
//=====================================================================================//

#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "PluginMeta.h"
#include "PluginActions.h"
#include "BJextAPI.h"

plugin_funcs_t gEditorfuncs;

namespace gizmo3d
{

namespace
{

constexpr float kPi = 3.14159265358979323846f;

enum GizmoMode
{
	MODE_TRANSLATE = 0,
	MODE_ROTATE    = 1,
	MODE_SCALE     = 2
};

enum AxisLock
{
	AXIS_NONE    = 0,
	AXIS_X       = 1,
	AXIS_Y       = 2,
	AXIS_Z       = 3,
	AXIS_PLANE_XY = 4,
	AXIS_PLANE_XZ = 5,
	AXIS_PLANE_YZ = 6,
	AXIS_ALL     = 7
};

struct Vec3
{
	float x, y, z;
};

static Vec3 vadd(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
static Vec3 vsub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
static Vec3 vmul(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
static float vdot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static Vec3 vcross(Vec3 a, Vec3 b) {
	return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
static float vlen(Vec3 a) { return std::sqrt(vdot(a, a)); }
static Vec3 vnorm(Vec3 a) {
	float l = vlen(a);
	return (l > 1e-6f) ? vmul(a, 1.0f / l) : Vec3{0.0f, 0.0f, 0.0f};
}

const bj_host_ext_t* g_hostExt = nullptr;

struct State
{
	bool enabled = true;
	int mode = MODE_TRANSLATE;
	bool modalActive = false;       // Started via G / R / S hotkey
	bool draggingHandle = false;    // Started via LMB on gizmo handle
	int hoverAxis = AXIS_NONE;
	int activeAxis = AXIS_NONE;

	float rotateSnapDeg = 15.0f;
	float scaleSnapStep = 0.1f;

	void* snapshot = nullptr;
	Vec3 pivot{0.0f, 0.0f, 0.0f};
	Vec3 dragPlaneNormal{0.0f, 0.0f, 1.0f};
	Vec3 dragStartHit{0.0f, 0.0f, 0.0f};
	Vec3 rotStartVec{1.0f, 0.0f, 0.0f};
	bool rotUsePlane = false;
	float rotFallbackSign = 1.0f;
	int dragStartX = 0;
	int dragStartY = 0;
	int dragCurX = 0;
	int dragCurY = 0;
	float lastGizmoSize = 64.0f;
};

State g_state;

static bool hasSceneTransformApi()
{
	return g_hostExt && g_hostExt->scene && g_hostExt->viewport && g_hostExt->render && g_hostExt->ui &&
	       g_hostExt->scene->pfnGetSelectionBounds &&
	       g_hostExt->scene->pfnTranslateSelection &&
	       g_hostExt->scene->pfnRotateSelection &&
	       g_hostExt->scene->pfnScaleSelection &&
	       g_hostExt->scene->pfnCaptureSelectionSnapshot &&
	       g_hostExt->scene->pfnRestoreSelectionSnapshot &&
	       g_hostExt->scene->pfnFreeSelectionSnapshot;
}

static void logMsg(const char* msg)
{
	if (g_hostExt && g_hostExt->ui && g_hostExt->ui->pfnLogMessage)
		g_hostExt->ui->pfnLogMessage(msg);
}

static bool getSelectionCenter(Vec3& outCenter)
{
	if (!hasSceneTransformApi()) return false;
	float mn[3]{}, mx[3]{};
	if (!g_hostExt->scene->pfnGetSelectionBounds(mn, mx)) return false;
	outCenter = {(mn[0] + mx[0]) * 0.5f, (mn[1] + mx[1]) * 0.5f, (mn[2] + mx[2]) * 0.5f};
	return true;
}

static float computeGizmoSize(Vec3 center, Vec3 camPos)
{
	float dist = vlen(vsub(center, camPos));
	float sz = dist * 0.16f;
	if (sz < 20.0f) sz = 20.0f;
	if (sz > 180.0f) sz = 180.0f;
	return sz;
}

// Closest distance between ray (ro + t*rd, t>=0) and line segment (a, b)
static float raySegmentDist(Vec3 ro, Vec3 rd, Vec3 a, Vec3 b, float& outRayT)
{
	Vec3 u = rd;
	Vec3 v = vsub(b, a);
	Vec3 w = vsub(ro, a);
	float aa = vdot(u, u);
	float bb = vdot(u, v);
	float cc = vdot(v, v);
	float dd = vdot(u, w);
	float ee = vdot(v, w);
	float D = aa * cc - bb * bb;
	float sN, sD = D;
	float tN, tD = D;

	if (D < 1e-6f) {
		sN = 0.0f; sD = 1.0f;
		tN = ee; tD = cc;
	} else {
		sN = (bb * ee - cc * dd);
		tN = (aa * ee - bb * dd);
		if (sN < 0.0f) { sN = 0.0f; tN = ee; tD = cc; }
	}
	if (tN < 0.0f) {
		tN = 0.0f;
		if (-dd < 0.0f) sN = 0.0f;
		else sN = -dd / std::max(1e-6f, aa);
		sD = 1.0f;
	} else if (tN > tD) {
		tN = tD;
		if ((-dd + bb) < 0.0f) sN = 0.0f;
		else sN = (-dd + bb) / std::max(1e-6f, aa);
		sD = 1.0f;
	}
	float sc = (std::fabs(sN) < 1e-6f) ? 0.0f : sN / sD;
	float tc = (std::fabs(tN) < 1e-6f) ? 0.0f : tN / tD;
	if (sc < 0.0f) sc = 0.0f;
	outRayT = sc;
	Vec3 dP = vsub(vadd(w, vmul(u, sc)), vmul(v, tc));
	return vlen(dP);
}

static bool rayPlaneIntersect(Vec3 ro, Vec3 rd, Vec3 p0, Vec3 normal, Vec3& outHit)
{
	float denom = vdot(rd, normal);
	if (std::fabs(denom) < 1e-5f) return false;
	float t = vdot(vsub(p0, ro), normal) / denom;
	if (t < 0.0f || t > 32768.0f) return false;
	outHit = vadd(ro, vmul(rd, t));
	return true;
}

static int pickGizmoHandle(Vec3 ro, Vec3 rd)
{
	if (!g_state.enabled) return AXIS_NONE;
	Vec3 c{};
	if (!getSelectionCenter(c)) return AXIS_NONE;

	float sz = computeGizmoSize(c, ro);
	g_state.lastGizmoSize = sz;
	float tol = sz * 0.14f;

	if (g_state.mode == MODE_TRANSLATE) {
		// Plane squares first (XY, XZ, YZ)
		float pMin = sz * 0.22f;
		float pMax = sz * 0.45f;
		Vec3 hit{};
		if (rayPlaneIntersect(ro, rd, c, {0, 0, 1}, hit)) {
			float lx = hit.x - c.x, ly = hit.y - c.y;
			if (lx >= pMin && lx <= pMax && ly >= pMin && ly <= pMax) return AXIS_PLANE_XY;
		}
		if (rayPlaneIntersect(ro, rd, c, {0, 1, 0}, hit)) {
			float lx = hit.x - c.x, lz = hit.z - c.z;
			if (lx >= pMin && lx <= pMax && lz >= pMin && lz <= pMax) return AXIS_PLANE_XZ;
		}
		if (rayPlaneIntersect(ro, rd, c, {1, 0, 0}, hit)) {
			float ly = hit.y - c.y, lz = hit.z - c.z;
			if (ly >= pMin && ly <= pMax && lz >= pMin && lz <= pMax) return AXIS_PLANE_YZ;
		}
	}

	if (g_state.mode == MODE_SCALE) {
		// Center cube for uniform scale
		float tRay = 0.0f;
		float dCenter = raySegmentDist(ro, rd, c, c, tRay);
		if (dCenter < sz * 0.16f) return AXIS_ALL;
	}

	if (g_state.mode == MODE_ROTATE) {
		// Pick closest ring
		float bestDist = tol * 1.15f;
		int best = AXIS_NONE;
		Vec3 axes[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
		int ids[3] = {AXIS_X, AXIS_Y, AXIS_Z};
		float r = sz * 0.92f;
		for (int i = 0; i < 3; ++i) {
			Vec3 hit{};
			if (!rayPlaneIntersect(ro, rd, c, axes[i], hit)) continue;
			float distFromCenter = vlen(vsub(hit, c));
			float ringErr = std::fabs(distFromCenter - r);
			if (ringErr < bestDist) {
				bestDist = ringErr;
				best = ids[i];
			}
		}
		return best;
	}

	// Axis arrows / scale stalks (Translate or Scale)
	float bestDist = tol;
	int best = AXIS_NONE;
	Vec3 dirs[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
	int ids[3] = {AXIS_X, AXIS_Y, AXIS_Z};
	for (int i = 0; i < 3; ++i) {
		float tRay = 0.0f;
		Vec3 end = vadd(c, vmul(dirs[i], sz));
		Vec3 start = vadd(c, vmul(dirs[i], sz * 0.15f));
		float d = raySegmentDist(ro, rd, start, end, tRay);
		if (d < bestDist) {
			bestDist = d;
			best = ids[i];
		}
	}
	return best;
}

static Vec3 chooseDragPlaneNormal(int axis, Vec3 camForward)
{
	if (axis == AXIS_PLANE_XY) return {0, 0, 1};
	if (axis == AXIS_PLANE_XZ) return {0, 1, 0};
	if (axis == AXIS_PLANE_YZ) return {1, 0, 0};
	if (axis == AXIS_X) {
		return (std::fabs(camForward.z) > std::fabs(camForward.y)) ? Vec3{0, 0, 1} : Vec3{0, 1, 0};
	}
	if (axis == AXIS_Y) {
		return (std::fabs(camForward.z) > std::fabs(camForward.x)) ? Vec3{0, 0, 1} : Vec3{1, 0, 0};
	}
	if (axis == AXIS_Z) {
		return (std::fabs(camForward.x) > std::fabs(camForward.y)) ? Vec3{1, 0, 0} : Vec3{0, 1, 0};
	}
	// Camera-facing plane for free grab / uniform scale
	return vnorm(vmul(camForward, -1.0f));
}

static Vec3 rotationAxisVec(int axis)
{
	if (axis == AXIS_X) return {1.0f, 0.0f, 0.0f};
	if (axis == AXIS_Y) return {0.0f, 1.0f, 0.0f};
	return {0.0f, 0.0f, 1.0f};
}

static void initDragPlaneAndStart(const bj_viewport_event_t* ev)
{
	float camPos[3]{}, camAng[3]{};
	Vec3 fwd{1, 0, 0};
	if (g_hostExt && g_hostExt->viewport && g_hostExt->viewport->pfnGetActiveCamera &&
	    g_hostExt->viewport->pfnGetActiveCamera(camPos, camAng)) {
		float yaw = camAng[1] * kPi / 180.0f;
		float pitch = camAng[0] * kPi / 180.0f;
		fwd = {std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw), -std::sin(pitch)};
	}

	Vec3 ro{ev->rayOrigin[0], ev->rayOrigin[1], ev->rayOrigin[2]};
	Vec3 rd{ev->rayDir[0], ev->rayDir[1], ev->rayDir[2]};

	if (g_state.mode == MODE_ROTATE) {
		Vec3 axisVec = rotationAxisVec(g_state.activeAxis);
		g_state.dragPlaneNormal = axisVec;
		float viewDot = vdot(fwd, axisVec);
		g_state.rotFallbackSign = (viewDot >= 0.0f) ? 1.0f : -1.0f;
		Vec3 hit{};
		if (std::fabs(vdot(rd, axisVec)) >= 0.08f &&
		    rayPlaneIntersect(ro, rd, g_state.pivot, axisVec, hit)) {
			Vec3 d = vsub(hit, g_state.pivot);
			if (vlen(d) > 1e-3f) {
				g_state.rotStartVec = vnorm(d);
				g_state.dragStartHit = hit;
				g_state.rotUsePlane = true;
				return;
			}
		}
		g_state.rotUsePlane = false;
		g_state.dragStartHit = g_state.pivot;
		return;
	}

	g_state.dragPlaneNormal = chooseDragPlaneNormal(g_state.activeAxis, fwd);
	if (!rayPlaneIntersect(ro, rd, g_state.pivot, g_state.dragPlaneNormal, g_state.dragStartHit)) {
		g_state.dragStartHit = g_state.pivot;
	}
}

static void beginTransform(int mode, int axis, const bj_viewport_event_t* ev, bool isModal)
{
	if (!hasSceneTransformApi()) return;
	Vec3 c{};
	if (!getSelectionCenter(c)) return;

	if (g_state.snapshot) {
		g_hostExt->scene->pfnFreeSelectionSnapshot(g_state.snapshot);
		g_state.snapshot = nullptr;
	}
	g_state.snapshot = g_hostExt->scene->pfnCaptureSelectionSnapshot();
	g_state.mode = mode;
	g_state.activeAxis = axis;
	g_state.modalActive = isModal;
	g_state.draggingHandle = !isModal;
	g_state.pivot = c;
	g_state.dragStartX = ev->mouseX;
	g_state.dragStartY = ev->mouseY;
	g_state.dragCurX = ev->mouseX;
	g_state.dragCurY = ev->mouseY;

	initDragPlaneAndStart(ev);
}

static void cancelTransform()
{
	if (g_state.snapshot && hasSceneTransformApi()) {
		g_hostExt->scene->pfnRestoreSelectionSnapshot(g_state.snapshot);
		g_hostExt->scene->pfnFreeSelectionSnapshot(g_state.snapshot);
		g_state.snapshot = nullptr;
	}
	g_state.modalActive = false;
	g_state.draggingHandle = false;
	g_state.activeAxis = AXIS_NONE;
	if (g_hostExt && g_hostExt->ui && g_hostExt->ui->pfnInvalidateViewport)
		g_hostExt->ui->pfnInvalidateViewport();
}

static void commitTransform()
{
	if (!g_state.snapshot) {
		g_state.modalActive = false;
		g_state.draggingHandle = false;
		g_state.activeAxis = AXIS_NONE;
		return;
	}
	// Restore snapshot, push a single undo entry, then re-apply? Simpler: save final delta by restoring?
	// Even simpler: pushUndo before final commit if we didn't push earlier — wait, Undo captures current state!
	// So we briefly capture final, restore initial, pushUndo, restore final. Zero drift, 1 clean Undo step!
	if (hasSceneTransformApi()) {
		void* finalSnap = g_hostExt->scene->pfnCaptureSelectionSnapshot();
		g_hostExt->scene->pfnRestoreSelectionSnapshot(g_state.snapshot);
		g_hostExt->scene->pfnPushUndo();
		g_hostExt->scene->pfnRestoreSelectionSnapshot(finalSnap);
		g_hostExt->scene->pfnFreeSelectionSnapshot(finalSnap);
		g_hostExt->scene->pfnFreeSelectionSnapshot(g_state.snapshot);
	}
	g_state.snapshot = nullptr;
	g_state.modalActive = false;
	g_state.draggingHandle = false;
	g_state.activeAxis = AXIS_NONE;
	if (g_hostExt && g_hostExt->ui && g_hostExt->ui->pfnInvalidateViewport)
		g_hostExt->ui->pfnInvalidateViewport();
}

static float snapVal(float v, float step)
{
	if (step <= 1e-5f) return v;
	return std::floor(v / step + 0.5f) * step;
}

static void applyActiveTransform(const bj_viewport_event_t* ev)
{
	if (!g_state.snapshot || !hasSceneTransformApi()) return;

	// Restore clean baseline before applying total delta (prevents drift & allows instant axis switching!)
	g_hostExt->scene->pfnRestoreSelectionSnapshot(g_state.snapshot);

	const bool doSnap = (ev->modifiers & BJ_MOD_CTRL) != 0;
	const float grid = (g_hostExt->viewport->pfnGetGridSize) ? static_cast<float>(std::max(1, g_hostExt->viewport->pfnGetGridSize())) : 16.0f;

	Vec3 ro{ev->rayOrigin[0], ev->rayOrigin[1], ev->rayOrigin[2]};
	Vec3 rd{ev->rayDir[0], ev->rayDir[1], ev->rayDir[2]};

	if (g_state.mode == MODE_TRANSLATE) {
		Vec3 hit{};
		if (!rayPlaneIntersect(ro, rd, g_state.pivot, g_state.dragPlaneNormal, hit)) return;
		Vec3 delta = vsub(hit, g_state.dragStartHit);
		int ax = g_state.activeAxis;
		if (ax == AXIS_X) { delta.y = 0.0f; delta.z = 0.0f; }
		else if (ax == AXIS_Y) { delta.x = 0.0f; delta.z = 0.0f; }
		else if (ax == AXIS_Z) { delta.x = 0.0f; delta.y = 0.0f; }
		else if (ax == AXIS_PLANE_XY) { delta.z = 0.0f; }
		else if (ax == AXIS_PLANE_XZ) { delta.y = 0.0f; }
		else if (ax == AXIS_PLANE_YZ) { delta.x = 0.0f; }

		if (doSnap) {
			if (ax == AXIS_X || ax == AXIS_PLANE_XY || ax == AXIS_PLANE_XZ || ax == AXIS_NONE || ax == AXIS_ALL)
				delta.x = snapVal(delta.x, grid);
			if (ax == AXIS_Y || ax == AXIS_PLANE_XY || ax == AXIS_PLANE_YZ || ax == AXIS_NONE || ax == AXIS_ALL)
				delta.y = snapVal(delta.y, grid);
			if (ax == AXIS_Z || ax == AXIS_PLANE_XZ || ax == AXIS_PLANE_YZ || ax == AXIS_NONE || ax == AXIS_ALL)
				delta.z = snapVal(delta.z, grid);
		}
		float d3[3] = {delta.x, delta.y, delta.z};
		g_hostExt->scene->pfnTranslateSelection(d3);
	}
	else if (g_state.mode == MODE_ROTATE) {
		int ax = g_state.activeAxis;
		Vec3 axisVec = rotationAxisVec(ax);
		float deg = 0.0f;
		bool computed = false;
		if (g_state.rotUsePlane && std::fabs(vdot(rd, axisVec)) >= 0.04f) {
			Vec3 hit{};
			if (rayPlaneIntersect(ro, rd, g_state.pivot, axisVec, hit)) {
				Vec3 d = vsub(hit, g_state.pivot);
				if (vlen(d) > 1e-3f) {
					Vec3 curVec = vnorm(d);
					float s = vdot(vcross(g_state.rotStartVec, curVec), axisVec);
					float c = vdot(g_state.rotStartVec, curVec);
					deg = std::atan2(s, c) * (180.0f / kPi);
					computed = true;
				}
			}
		}
		if (!computed) {
			float dx = static_cast<float>(ev->mouseX - g_state.dragStartX);
			float dy = static_cast<float>(ev->mouseY - g_state.dragStartY);
			deg = (dx - dy * 0.5f) * 0.45f * g_state.rotFallbackSign;
		}
		if (doSnap) deg = snapVal(deg, g_state.rotateSnapDeg);
		float ang[3] = {0.0f, 0.0f, 0.0f}; // pitch(Y), yaw(Z), roll(X)
		if (ax == AXIS_X) ang[2] = deg;
		else if (ax == AXIS_Y) ang[0] = deg;
		else ang[1] = deg; // default Z yaw
		float p3[3] = {g_state.pivot.x, g_state.pivot.y, g_state.pivot.z};
		g_hostExt->scene->pfnRotateSelection(p3, ang);
	}
	else if (g_state.mode == MODE_SCALE) {
		float dx = static_cast<float>(ev->mouseX - g_state.dragStartX);
		float dy = static_cast<float>(ev->mouseY - g_state.dragStartY);
		float factor = 1.0f + (dx - dy * 0.5f) * 0.008f;
		if (factor < 0.05f) factor = 0.05f;
		if (factor > 20.0f) factor = 20.0f;
		if (doSnap) factor = std::max(0.1f, snapVal(factor, g_state.scaleSnapStep));
		float s3[3] = {1.0f, 1.0f, 1.0f};
		int ax = g_state.activeAxis;
		if (ax == AXIS_X) s3[0] = factor;
		else if (ax == AXIS_Y) s3[1] = factor;
		else if (ax == AXIS_Z) s3[2] = factor;
		else if (ax == AXIS_PLANE_XY) { s3[0] = factor; s3[1] = factor; }
		else if (ax == AXIS_PLANE_XZ) { s3[0] = factor; s3[2] = factor; }
		else if (ax == AXIS_PLANE_YZ) { s3[1] = factor; s3[2] = factor; }
		else { s3[0] = s3[1] = s3[2] = factor; }
		float p3[3] = {g_state.pivot.x, g_state.pivot.y, g_state.pivot.z};
		g_hostExt->scene->pfnScaleSelection(p3, s3);
	}
}

static void updateAxisLockPlane(const bj_viewport_event_t* ev)
{
	initDragPlaneAndStart(ev);
}

static int onViewportInput(const bj_viewport_event_t* ev, void*)
{
	if (!ev || !g_state.enabled || !hasSceneTransformApi()) return 0;

	const bool transforming = g_state.modalActive || g_state.draggingHandle;

	if (ev->type == BJ_VP_EVENT_KEY_PRESS) {
		int k = ev->key;
		if (transforming) {
			if (k == 27) { cancelTransform(); return 1; }
			if (k == 13) { commitTransform(); return 1; }
			bool shift = (ev->modifiers & BJ_MOD_SHIFT) != 0;
			int newAxis = -1;
			if (k == 'X') newAxis = shift ? AXIS_PLANE_YZ : AXIS_X;
			else if (k == 'Y') newAxis = shift ? AXIS_PLANE_XZ : AXIS_Y;
			else if (k == 'Z') newAxis = shift ? AXIS_PLANE_XY : AXIS_Z;
			if (newAxis >= 0) {
				g_state.activeAxis = (g_state.activeAxis == newAxis) ? AXIS_ALL : newAxis;
				updateAxisLockPlane(ev);
				applyActiveTransform(ev);
				return 1;
			}
			return 0;
		}

		// Start Blender-style modal transform when something is selected.
		// Use Shift+S for Scale so bare 'S' never conflicts with WASD camera movement.
		const bool shift = (ev->modifiers & BJ_MOD_SHIFT) != 0;
		Vec3 c{};
		if (!getSelectionCenter(c)) return 0;
		if (k == 'G' && !shift) { beginTransform(MODE_TRANSLATE, AXIS_ALL, ev, true); logMsg("Gizmo: Grab (X/Y/Z axis, Shift+axis plane, Ctrl snap, LMB/Enter ok, RMB/Esc cancel)"); return 1; }
		if (k == 'R' && !shift) { beginTransform(MODE_ROTATE, AXIS_Z, ev, true); logMsg("Gizmo: Rotate (X/Y/Z axis, Ctrl 15deg snap, LMB/Enter ok, RMB/Esc cancel)"); return 1; }
		if (k == 'S' && shift)  { beginTransform(MODE_SCALE, AXIS_ALL, ev, true); logMsg("Gizmo: Scale (X/Y/Z axis, Shift+axis plane, Ctrl snap, LMB/Enter ok, RMB/Esc cancel)"); return 1; }
		return 0;
	}

	if (ev->type == BJ_VP_EVENT_MOUSE_PRESS) {
		if (g_state.modalActive) {
			if (ev->button == BJ_BTN_LEFT) { commitTransform(); return 1; }
			if (ev->button == BJ_BTN_RIGHT) { cancelTransform(); return 1; }
			return 0;
		}
		if (ev->button == BJ_BTN_LEFT) {
			Vec3 ro{ev->rayOrigin[0], ev->rayOrigin[1], ev->rayOrigin[2]};
			Vec3 rd{ev->rayDir[0], ev->rayDir[1], ev->rayDir[2]};
			int hit = pickGizmoHandle(ro, rd);
			if (hit != AXIS_NONE) {
				beginTransform(g_state.mode, hit, ev, false);
				return 1;
			}
		} else if (ev->button == BJ_BTN_RIGHT && g_state.draggingHandle) {
			cancelTransform();
			return 1;
		}
		return 0;
	}

	if (ev->type == BJ_VP_EVENT_MOUSE_MOVE) {
		g_state.dragCurX = ev->mouseX;
		g_state.dragCurY = ev->mouseY;
		if (transforming) {
			applyActiveTransform(ev);
			return 1;
		}
		Vec3 ro{ev->rayOrigin[0], ev->rayOrigin[1], ev->rayOrigin[2]};
		Vec3 rd{ev->rayDir[0], ev->rayDir[1], ev->rayDir[2]};
		int newHover = pickGizmoHandle(ro, rd);
		if (newHover != g_state.hoverAxis) {
			g_state.hoverAxis = newHover;
			return 1;
		}
		return 0;
	}

	if (ev->type == BJ_VP_EVENT_MOUSE_RELEASE) {
		if (g_state.draggingHandle && ev->button == BJ_BTN_LEFT) {
			commitTransform();
			return 1;
		}
		return 0;
	}

	return 0;
}

static void drawAxisColor(int axisId, float r, float g, float b)
{
	if (g_state.activeAxis == axisId) {
		glColor3f(1.0f, 0.95f, 0.25f);
	} else if (g_state.hoverAxis == axisId) {
		glColor3f(std::min(1.0f, r + 0.45f), std::min(1.0f, g + 0.45f), std::min(1.0f, b + 0.45f));
	} else {
		glColor3f(r, g, b);
	}
}

static void drawCone(Vec3 base, Vec3 dir, float height, float radius)
{
	Vec3 up = (std::fabs(dir.z) < 0.9f) ? Vec3{0, 0, 1} : Vec3{1, 0, 0};
	Vec3 u = vnorm(vcross(dir, up));
	Vec3 v = vnorm(vcross(dir, u));
	Vec3 tip = vadd(base, vmul(dir, height));

	const int segs = 12;
	glBegin(GL_TRIANGLES);
	for (int i = 0; i < segs; ++i) {
		float a0 = (2.0f * kPi * i) / segs;
		float a1 = (2.0f * kPi * (i + 1)) / segs;
		Vec3 p0 = vadd(base, vadd(vmul(u, std::cos(a0) * radius), vmul(v, std::sin(a0) * radius)));
		Vec3 p1 = vadd(base, vadd(vmul(u, std::cos(a1) * radius), vmul(v, std::sin(a1) * radius)));
		glVertex3f(tip.x, tip.y, tip.z);
		glVertex3f(p0.x, p0.y, p0.z);
		glVertex3f(p1.x, p1.y, p1.z);
	}
	glEnd();
}

static void drawCube(Vec3 c, float h)
{
	glBegin(GL_QUADS);
	glVertex3f(c.x - h, c.y - h, c.z + h); glVertex3f(c.x + h, c.y - h, c.z + h);
	glVertex3f(c.x + h, c.y + h, c.z + h); glVertex3f(c.x - h, c.y + h, c.z + h);
	glVertex3f(c.x - h, c.y - h, c.z - h); glVertex3f(c.x - h, c.y + h, c.z - h);
	glVertex3f(c.x + h, c.y + h, c.z - h); glVertex3f(c.x + h, c.y - h, c.z - h);
	glVertex3f(c.x - h, c.y + h, c.z - h); glVertex3f(c.x - h, c.y + h, c.z + h);
	glVertex3f(c.x + h, c.y + h, c.z + h); glVertex3f(c.x + h, c.y + h, c.z - h);
	glVertex3f(c.x - h, c.y - h, c.z - h); glVertex3f(c.x + h, c.y - h, c.z - h);
	glVertex3f(c.x + h, c.y - h, c.z + h); glVertex3f(c.x - h, c.y - h, c.z + h);
	glVertex3f(c.x + h, c.y - h, c.z - h); glVertex3f(c.x + h, c.y + h, c.z - h);
	glVertex3f(c.x + h, c.y + h, c.z + h); glVertex3f(c.x + h, c.y - h, c.z + h);
	glVertex3f(c.x - h, c.y - h, c.z - h); glVertex3f(c.x - h, c.y - h, c.z + h);
	glVertex3f(c.x - h, c.y + h, c.z + h); glVertex3f(c.x - h, c.y + h, c.z - h);
	glEnd();
}

static void drawRingBlender(Vec3 c, Vec3 axis, Vec3 camPos, float radius, int axisId, float cr, float cg, float cb)
{
	Vec3 up = (std::fabs(axis.z) < 0.9f) ? Vec3{0, 0, 1} : Vec3{1, 0, 0};
	Vec3 u = vnorm(vcross(axis, up));
	Vec3 v = vnorm(vcross(axis, u));
	Vec3 toCam = vnorm(vsub(camPos, c));

	const bool isActive = (g_state.activeAxis == axisId);
	const bool isHover  = (g_state.hoverAxis == axisId);
	float r = cr, g = cg, b = cb;
	if (isActive) { r = 1.0f; g = 0.95f; b = 0.25f; }
	else if (isHover) { r = std::min(1.0f, cr + 0.45f); g = std::min(1.0f, cg + 0.45f); b = std::min(1.0f, cb + 0.45f); }

	const int segs = 64;
	// Back half (dimmed for clean 3D depth perception)
	if (!isActive) {
		glLineWidth(1.5f);
		glColor4f(r, g, b, 0.16f);
		glBegin(GL_LINES);
		for (int i = 0; i < segs; ++i) {
			float a0 = (2.0f * kPi * i) / segs;
			float a1 = (2.0f * kPi * (i + 1)) / segs;
			Vec3 p0 = vadd(c, vadd(vmul(u, std::cos(a0) * radius), vmul(v, std::sin(a0) * radius)));
			Vec3 p1 = vadd(c, vadd(vmul(u, std::cos(a1) * radius), vmul(v, std::sin(a1) * radius)));
			Vec3 midDir = vnorm(vsub(vmul(vadd(p0, p1), 0.5f), c));
			if (vdot(midDir, toCam) < 0.0f) {
				glVertex3f(p0.x, p0.y, p0.z);
				glVertex3f(p1.x, p1.y, p1.z);
			}
		}
		glEnd();
	}

	// Front half (or full circle when actively rotating this axis)
	glLineWidth(isActive ? 3.5f : (isHover ? 3.4f : 2.8f));
	glColor4f(r, g, b, 0.96f);
	glBegin(GL_LINES);
	for (int i = 0; i < segs; ++i) {
		float a0 = (2.0f * kPi * i) / segs;
		float a1 = (2.0f * kPi * (i + 1)) / segs;
		Vec3 p0 = vadd(c, vadd(vmul(u, std::cos(a0) * radius), vmul(v, std::sin(a0) * radius)));
		Vec3 p1 = vadd(c, vadd(vmul(u, std::cos(a1) * radius), vmul(v, std::sin(a1) * radius)));
		Vec3 midDir = vnorm(vsub(vmul(vadd(p0, p1), 0.5f), c));
		if (isActive || vdot(midDir, toCam) >= 0.0f) {
			glVertex3f(p0.x, p0.y, p0.z);
			glVertex3f(p1.x, p1.y, p1.z);
		}
	}
	glEnd();
}

static void drawBillboardDisc(Vec3 c, Vec3 camPos, float radius, float r, float g, float b, float alpha, bool outline)
{
	Vec3 n = vnorm(vsub(camPos, c));
	Vec3 up = (std::fabs(n.z) < 0.9f) ? Vec3{0, 0, 1} : Vec3{1, 0, 0};
	Vec3 u = vnorm(vcross(n, up));
	Vec3 v = vnorm(vcross(n, u));
	const int segs = 64;
	glColor4f(r, g, b, alpha);
	glBegin(outline ? GL_LINE_LOOP : GL_TRIANGLE_FAN);
	if (!outline) glVertex3f(c.x, c.y, c.z);
	for (int i = 0; i <= segs; ++i) {
		float a = (2.0f * kPi * i) / segs;
		Vec3 p = vadd(c, vadd(vmul(u, std::cos(a) * radius), vmul(v, std::sin(a) * radius)));
		glVertex3f(p.x, p.y, p.z);
	}
	glEnd();
}

static void onRenderOverlay(int, const float* camPos3, void*)
{
	if (!g_state.enabled || !camPos3) return;
	Vec3 c{};
	if (!getSelectionCenter(c)) return;

	Vec3 camPos{camPos3[0], camPos3[1], camPos3[2]};
	float sz = computeGizmoSize(c, camPos);
	g_state.lastGizmoSize = sz;

	glPushAttrib(GL_ENABLE_BIT | GL_LINE_BIT | GL_POINT_BIT | GL_COLOR_BUFFER_BIT | GL_CURRENT_BIT);
	glDisable(GL_TEXTURE_2D);
	glDisable(GL_LIGHTING);
	glDisable(GL_DEPTH_TEST);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glEnable(GL_LINE_SMOOTH);
	glHint(GL_LINE_SMOOTH_HINT, GL_NICEST);
	glEnable(GL_POINT_SMOOTH);

	// Draw axis guide line during modal/drag transforms
	if (g_state.modalActive || g_state.draggingHandle) {
		const float ext = 4096.0f;
		glLineWidth(1.5f);
		if (g_state.activeAxis == AXIS_X || g_state.activeAxis == AXIS_PLANE_XY || g_state.activeAxis == AXIS_PLANE_XZ) {
			glColor4f(1.0f, 0.25f, 0.25f, 0.65f);
			glBegin(GL_LINES);
			glVertex3f(c.x - ext, c.y, c.z); glVertex3f(c.x + ext, c.y, c.z);
			glEnd();
		}
		if (g_state.activeAxis == AXIS_Y || g_state.activeAxis == AXIS_PLANE_XY || g_state.activeAxis == AXIS_PLANE_YZ) {
			glColor4f(0.25f, 1.0f, 0.25f, 0.65f);
			glBegin(GL_LINES);
			glVertex3f(c.x, c.y - ext, c.z); glVertex3f(c.x, c.y + ext, c.z);
			glEnd();
		}
		if (g_state.activeAxis == AXIS_Z || g_state.activeAxis == AXIS_PLANE_XZ || g_state.activeAxis == AXIS_PLANE_YZ) {
			glColor4f(0.30f, 0.55f, 1.0f, 0.65f);
			glBegin(GL_LINES);
			glVertex3f(c.x, c.y, c.z - ext); glVertex3f(c.x, c.y, c.z + ext);
			glEnd();
		}
	}

	if (g_state.mode == MODE_TRANSLATE) {
		// Plane handles
		float p0 = sz * 0.22f, p1 = sz * 0.45f;
		auto drawPlaneQuad = [&](int id, float r, float g, float b, Vec3 v0, Vec3 v1, Vec3 v2, Vec3 v3) {
			float a = (g_state.activeAxis == id || g_state.hoverAxis == id) ? 0.55f : 0.22f;
			glColor4f(r, g, b, a);
			glBegin(GL_QUADS);
			glVertex3f(v0.x, v0.y, v0.z); glVertex3f(v1.x, v1.y, v1.z);
			glVertex3f(v2.x, v2.y, v2.z); glVertex3f(v3.x, v3.y, v3.z);
			glEnd();
		};
		drawPlaneQuad(AXIS_PLANE_XY, 0.9f, 0.9f, 0.2f, {c.x+p0, c.y+p0, c.z}, {c.x+p1, c.y+p0, c.z}, {c.x+p1, c.y+p1, c.z}, {c.x+p0, c.y+p1, c.z});
		drawPlaneQuad(AXIS_PLANE_XZ, 0.2f, 0.9f, 0.9f, {c.x+p0, c.y, c.z+p0}, {c.x+p1, c.y, c.z+p0}, {c.x+p1, c.y, c.z+p1}, {c.x+p0, c.y, c.z+p1});
		drawPlaneQuad(AXIS_PLANE_YZ, 0.9f, 0.2f, 0.9f, {c.x, c.y+p0, c.z+p0}, {c.x, c.y+p1, c.z+p0}, {c.x, c.y+p1, c.z+p1}, {c.x, c.y+p0, c.z+p1});

		glLineWidth(2.8f);
		glBegin(GL_LINES);
		drawAxisColor(AXIS_X, 0.95f, 0.22f, 0.22f); glVertex3f(c.x, c.y, c.z); glVertex3f(c.x + sz, c.y, c.z);
		drawAxisColor(AXIS_Y, 0.22f, 0.90f, 0.22f); glVertex3f(c.x, c.y, c.z); glVertex3f(c.x, c.y + sz, c.z);
		drawAxisColor(AXIS_Z, 0.28f, 0.55f, 1.00f); glVertex3f(c.x, c.y, c.z); glVertex3f(c.x, c.y, c.z + sz);
		glEnd();

		float ch = sz * 0.22f, cr = sz * 0.065f;
		drawAxisColor(AXIS_X, 0.95f, 0.22f, 0.22f); drawCone({c.x + sz, c.y, c.z}, {1, 0, 0}, ch, cr);
		drawAxisColor(AXIS_Y, 0.22f, 0.90f, 0.22f); drawCone({c.x, c.y + sz, c.z}, {0, 1, 0}, ch, cr);
		drawAxisColor(AXIS_Z, 0.28f, 0.55f, 1.00f); drawCone({c.x, c.y, c.z + sz}, {0, 0, 1}, ch, cr);
	}
	else if (g_state.mode == MODE_ROTATE) {
		float r = sz * 0.92f;
		// Subtle translucent sphere backdrop + crisp outer silhouette ring (Blender style)
		drawBillboardDisc(c, camPos, r, 1.0f, 1.0f, 1.0f, 0.08f, false);
		glLineWidth(1.4f);
		drawBillboardDisc(c, camPos, r * 1.12f, 0.92f, 0.92f, 0.95f, 0.55f, true);

		// X / Y / Z rings with front/back hemisphere dimming
		drawRingBlender(c, {1, 0, 0}, camPos, r, AXIS_X, 0.95f, 0.25f, 0.25f);
		drawRingBlender(c, {0, 1, 0}, camPos, r, AXIS_Y, 0.25f, 0.92f, 0.30f);
		drawRingBlender(c, {0, 0, 1}, camPos, r, AXIS_Z, 0.30f, 0.58f, 1.00f);

		// Center pivot dot
		glPointSize(5.5f);
		glColor4f(1.0f, 1.0f, 1.0f, 0.92f);
		glBegin(GL_POINTS);
		glVertex3f(c.x, c.y, c.z);
		glEnd();
	}
	else if (g_state.mode == MODE_SCALE) {
		glLineWidth(2.8f);
		glBegin(GL_LINES);
		drawAxisColor(AXIS_X, 0.95f, 0.22f, 0.22f); glVertex3f(c.x, c.y, c.z); glVertex3f(c.x + sz, c.y, c.z);
		drawAxisColor(AXIS_Y, 0.22f, 0.90f, 0.22f); glVertex3f(c.x, c.y, c.z); glVertex3f(c.x, c.y + sz, c.z);
		drawAxisColor(AXIS_Z, 0.28f, 0.55f, 1.00f); glVertex3f(c.x, c.y, c.z); glVertex3f(c.x, c.y, c.z + sz);
		glEnd();

		float hs = sz * 0.08f;
		drawAxisColor(AXIS_X, 0.95f, 0.22f, 0.22f); drawCube({c.x + sz, c.y, c.z}, hs);
		drawAxisColor(AXIS_Y, 0.22f, 0.90f, 0.22f); drawCube({c.x, c.y + sz, c.z}, hs);
		drawAxisColor(AXIS_Z, 0.28f, 0.55f, 1.00f); drawCube({c.x, c.y, c.z + sz}, hs);
		drawAxisColor(AXIS_ALL, 0.92f, 0.92f, 0.92f); drawCube(c, hs * 1.15f);
	}

	glPopAttrib();
}

static void syncToolbarChecks()
{
	if (!g_hostExt || !g_hostExt->ui || !g_hostExt->ui->pfnSetToolbarButtonChecked) return;
	g_hostExt->ui->pfnSetToolbarButtonChecked("vpGizmo3D.toggle", g_state.enabled ? 1 : 0);
	g_hostExt->ui->pfnSetToolbarButtonChecked("vpGizmo3D.translate", (g_state.enabled && g_state.mode == MODE_TRANSLATE) ? 1 : 0);
	g_hostExt->ui->pfnSetToolbarButtonChecked("vpGizmo3D.rotate", (g_state.enabled && g_state.mode == MODE_ROTATE) ? 1 : 0);
	g_hostExt->ui->pfnSetToolbarButtonChecked("vpGizmo3D.scale", (g_state.enabled && g_state.mode == MODE_SCALE) ? 1 : 0);
}

static void registerHooks()
{
	if (!g_hostExt) return;
	if (g_hostExt->render && g_hostExt->render->pfnRegisterOverlayHook)
		g_hostExt->render->pfnRegisterOverlayHook(onRenderOverlay, nullptr);
	if (g_hostExt->viewport && g_hostExt->viewport->pfnRegisterViewportInputHook)
		g_hostExt->viewport->pfnRegisterViewportInputHook(onViewportInput, nullptr);
	if (g_hostExt->ui && g_hostExt->ui->pfnInvalidateViewport)
		g_hostExt->ui->pfnInvalidateViewport();
	syncToolbarChecks();
}

static void actionToggle(int)
{
	g_state.enabled = !g_state.enabled;
	if (!g_state.enabled) cancelTransform();
	else registerHooks();
	syncToolbarChecks();
	logMsg(g_state.enabled ? "vpGizmo3D: ON (G=Move, R=Rotate, Shift+S=Scale, X/Y/Z axis, Ctrl=Snap)" : "vpGizmo3D: OFF");
}

static void actionModeTranslate(int)
{
	g_state.enabled = true;
	g_state.mode = MODE_TRANSLATE;
	registerHooks();
	logMsg("vpGizmo3D: Translate Mode");
}

static void actionModeRotate(int)
{
	g_state.enabled = true;
	g_state.mode = MODE_ROTATE;
	registerHooks();
	logMsg("vpGizmo3D: Rotate Mode");
}

static void actionModeScale(int)
{
	g_state.enabled = true;
	g_state.mode = MODE_SCALE;
	registerHooks();
	logMsg("vpGizmo3D: Scale Mode");
}

static void tbToggle(void*)    { actionToggle(0); }
static void tbTranslate(void*) { actionModeTranslate(0); }
static void tbRotate(void*)    { actionModeRotate(0); }
static void tbScale(void*)     { actionModeScale(0); }

static void registerToolbarButtons()
{
	if (!g_hostExt || !g_hostExt->ui || !g_hostExt->ui->pfnRegisterToolbarButton) return;
	bj_toolbar_item_t items[] = {
		{"vpGizmo3D.toggle",    "Gizmo",  "Toggle 3D Gizmo",                  "gizmo",  BJ_TOOLBAR_PLUGINS, 1, g_state.enabled ? 1 : 0, tbToggle, nullptr},
		{"vpGizmo3D.translate", "Move",   "3D Gizmo: Translate Mode (G)",     "move",   BJ_TOOLBAR_PLUGINS, 1, (g_state.enabled && g_state.mode == MODE_TRANSLATE) ? 1 : 0, tbTranslate, nullptr},
		{"vpGizmo3D.rotate",    "Rotate", "3D Gizmo: Rotate Mode (R)",        "rotate", BJ_TOOLBAR_PLUGINS, 1, (g_state.enabled && g_state.mode == MODE_ROTATE) ? 1 : 0, tbRotate, nullptr},
		{"vpGizmo3D.scale",     "Scale",  "3D Gizmo: Scale Mode (Shift+S)",   "scale",  BJ_TOOLBAR_PLUGINS, 1, (g_state.enabled && g_state.mode == MODE_SCALE) ? 1 : 0, tbScale, nullptr},
	};
	for (const auto& it : items) {
		g_hostExt->ui->pfnRegisterToolbarButton(&it);
	}
}

static pluginActionDesc_t g_actions[] = {
	{
		"vpGizmo3D.toggle",
		"Toggle 3D &Gizmo (Blender G/R/S)",
		"Show/hide interactive 3D transform gizmo in the 3D viewport",
		"Gizmo 3D",
		0, 0,
		actionToggle
	},
	{
		"vpGizmo3D.translate",
		"Gizmo: &Translate Mode",
		"Switch 3D gizmo to Translate (Move) mode",
		"Gizmo 3D",
		0, 0,
		actionModeTranslate
	},
	{
		"vpGizmo3D.rotate",
		"Gizmo: &Rotate Mode",
		"Switch 3D gizmo to Rotate mode",
		"Gizmo 3D",
		0, 0,
		actionModeRotate
	},
	{
		"vpGizmo3D.scale",
		"Gizmo: &Scale Mode",
		"Switch 3D gizmo to Scale mode",
		"Gizmo 3D",
		0, 0,
		actionModeScale
	}
};

} // namespace
} // namespace gizmo3d

DLL_EXPORT int vpMain(plugin_funcs_t* editorFuncs, int editorPluginVersion)
{
	if (!editorFuncs || editorFuncs->m_intefaceVersion < sizeof(plugin_funcs_t))
		return -1;
	if (editorPluginVersion != PLUGIN_VERSION)
		return PLUGIN_VERSION;
	size_t copySize = editorFuncs->m_intefaceVersion;
	if (copySize > sizeof(gEditorfuncs))
		copySize = sizeof(gEditorfuncs);
	memcpy(&gEditorfuncs, editorFuncs, copySize);
	return 0;
}

DLL_EXPORT int vpBlackJackExtInit(const bj_host_ext_t* hostExt, int version)
{
	if (!hostExt || version < 2 || hostExt->structSize < sizeof(bj_host_ext_t))
		return -1;
	gizmo3d::g_hostExt = hostExt;
	if (gizmo3d::hasSceneTransformApi()) {
		gizmo3d::registerToolbarButtons();
		gizmo3d::registerHooks();
		gizmo3d::logMsg("vpGizmo3D loaded (G=Grab, R=Rotate, Shift+S=Scale, X/Y/Z axis, Shift+axis plane, Ctrl=Snap)");
		return 0;
	}
	gizmo3d::logMsg("vpGizmo3D: host missing BJextAPI v3 scene/viewport transform hooks");
	return -1;
}

DLL_EXPORT int vpEnumActions(pfnRegisterAction callback, void* context)
{
	if (!callback) return 0;
	for (auto& act : gizmo3d::g_actions)
		callback(&act, context);
	return 1;
}
