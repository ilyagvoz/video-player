// The flat VR view as the player drew it before it drew at the window's size:
// at the file's own size (vr_width x vr_height), scaled by mpv after it.
// What compare_vr_view.py compares today's view (src/player/VrShader.cpp)
// with. Nothing else uses it.
//!PARAM vr_projection
//!DESC 0: whole sphere, 1: half sphere, 2: fisheye
//!TYPE DYNAMIC int
//!MINIMUM 0
//!MAXIMUM 2
1

//!PARAM vr_stereo
//!DESC 0: one eye, 1: side by side, 2: one above the other
//!TYPE DYNAMIC int
//!MINIMUM 0
//!MAXIMUM 2
0

//!PARAM vr_fov
//!DESC degrees across a fisheye's circle
//!TYPE DYNAMIC float
//!MINIMUM 1.0
//!MAXIMUM 360.0
180.0

//!PARAM vr_yaw
//!DESC degrees right of straight ahead
//!TYPE DYNAMIC float
//!MINIMUM -360.0
//!MAXIMUM 360.0
0.0

//!PARAM vr_pitch
//!DESC degrees above the horizon
//!TYPE DYNAMIC float
//!MINIMUM -90.0
//!MAXIMUM 90.0
0.0

//!PARAM vr_width
//!TYPE DYNAMIC int
//!MINIMUM 2
//!MAXIMUM 16384
1920

//!PARAM vr_height
//!TYPE DYNAMIC int
//!MINIMUM 2
//!MAXIMUM 16384
1080

//!HOOK MAIN
//!BIND HOOKED
//!WIDTH vr_width
//!HEIGHT vr_height
//!DESC flat VR view

#define VR_PI 3.14159265358979

vec4 vr_weights(float t)
{
    // spline16, at 1+t, t, 1-t and 2-t from the pixels around.
    float s = 1.0 - t;
    return vec4(((-1.0 / 3.0 * t + 4.0 / 5.0) * t - 7.0 / 15.0) * t,
                ((t - 9.0 / 5.0) * t - 1.0 / 5.0) * t + 1.0,
                ((s - 9.0 / 5.0) * s - 1.0 / 5.0) * s + 1.0,
                ((-1.0 / 3.0 * s + 4.0 / 5.0) * s - 7.0 / 15.0) * s);
}

vec4 hook()
{
    vec2 at = HOOKED_pos;
    float across = tan(radians(100.000 / 2.0));
    vec2 plane = vec2((at.x * 2.0 - 1.0) * across, (1.0 - at.y * 2.0) * across * 0.562500000);
    vec3 d = normalize(vec3(plane, 1.0));
    float yaw = radians(vr_yaw), pitch = radians(vr_pitch);
    float up = d.y * cos(pitch) + d.z * sin(pitch);
    float ahead = -d.y * sin(pitch) + d.z * cos(pitch);
    d = vec3(d.x * cos(yaw) + ahead * sin(yaw), up, -d.x * sin(yaw) + ahead * cos(yaw));

    // Where one eye's picture has it, 0 to 1 from its top left corner.
    vec2 uv;
    if (vr_projection == 2) {
        float off = length(d.xy);
        float r = atan(off, d.z) / radians(vr_fov);
        uv = off > 1e-7 ? vec2(0.5 + r * d.x / off, 0.5 - r * d.y / off) : vec2(0.5);
    } else {
        float round = vr_projection == 0 ? 2.0 * VR_PI : VR_PI;
        uv = vec2(0.5 + atan(d.x, d.z) / round, 0.5 - asin(clamp(d.y, -1.0, 1.0)) / VR_PI);
    }

    vec2 eye = HOOKED_size;
    if (vr_stereo == 1)
        eye.x = floor(eye.x / 2.0);
    else if (vr_stereo == 2)
        eye.y = floor(eye.y / 2.0);

    vec2 place = uv * eye - 0.5;
    vec2 base = floor(place);
    vec4 wx = vr_weights(place.x - base.x), wy = vr_weights(place.y - base.y);
    vec4 sum = vec4(0.0);
    for (int j = 0; j < 4; j++) {
        float y = clamp(base.y + float(j - 1), 0.0, eye.y - 1.0);
        vec4 row = vec4(0.0);
        for (int i = 0; i < 4; i++) {
            float x = base.x + float(i - 1);
            // A whole sphere goes on at its other side.
            x = vr_projection == 0 ? mod(x + eye.x, eye.x) : clamp(x, 0.0, eye.x - 1.0);
            row += wx[i] * HOOKED_tex((vec2(x, y) + 0.5) / HOOKED_size);
        }
        sum += wy[j] * row;
    }
    return sum;
}
