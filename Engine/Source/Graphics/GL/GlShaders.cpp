// The OpenGL backend's shaders (GLSL 4.30 core), compiled once in GFX_Initialize. The forward pair is the GameCube's
// fixed pipeline written out: lighting per vertex as GX's colour channels do it (GxUtils.cpp's SetupLightingChannels:
// ambient plus each light's clamped N.L times GX's distance attenuation, the sum clamped, times the material colour),
// then the texture slots as BindMaterial's TEV stages (ConfigTev), each stage clamped to 0..1 as GX clamps them,
// the material stage, the vertex colour stage, the alpha compare and GX's fog. The Vulkan shaders (Engine/Shaders/
// GLSL/src) are the reference only where GX does nothing of its own: the specular, done per pixel here.
#if API_GL

#include "Graphics/GL/GlTypes.h"
#include "Log.h"

#include <string>

// Every vertex shader that draws the 3D scene goes through this: a receiver of projected shadows is drawn again
// over itself with depth LEQUAL, so its position must come out the same to the bit in both programs ("invariant",
// and the same expression in each). Without glClipControl the 0..1 depth Octave's matrices make (GLM_FORCE_DEPTH_
// ZERO_TO_ONE) is stretched to GL's -1..1 here instead.
static const char* kClipNative = "#define OCT_CLIP(p) (p)\n";
static const char* kClipFix = "#define OCT_CLIP(p) vec4((p).xy, (p).z * 2.0 - (p).w, (p).w)\n";

static const char* kForwardVert = R"(
layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec2 aUv0;
layout(location = 2) in vec2 aUv1;
layout(location = 3) in vec3 aNormal;
layout(location = 4) in vec4 aColor;

uniform mat4 uWVP;
uniform mat4 uWorld;
uniform mat3 uNormalMtx;
uniform mat4 uView;
uniform vec4 uUvOffsetScale[2];
uniform int uHasNormals;
uniform int uLit;
uniform vec4 uMatColor;
uniform vec3 uAmbient;
uniform int uNumLights;
uniform vec4 uLightPos[8];
uniform vec3 uLightColor[8];
uniform vec2 uLightAtten[8];

out vec2 vUv0;
out vec2 vUv1;
out vec2 vUvEnv;
out vec4 vColor;
out vec4 vLit;
out vec3 vWorldPos;
out vec3 vWorldNormal;
out float vViewDepth;

invariant gl_Position;

void main()
{
    vec4 world = uWorld * vec4(aPosition, 1.0);
    gl_Position = OCT_CLIP(uWVP * vec4(aPosition, 1.0));

    vec3 n = uNormalMtx * aNormal;
    n = (dot(n, n) > 0.0) ? normalize(n) : vec3(0.0, 1.0, 0.0);

    // UV offset then scale (BindMaterial's GX_TEXMTX0/1: guMtxTrans, then guMtxScaleApply)
    vUv0 = (aUv0 + uUvOffsetScale[0].xy) * uUvOffsetScale[0].zw;
    vUv1 = (aUv1 + uUvOffsetScale[1].xy) * uUvOffsetScale[1].zw;

    // UV_MAP_ENVIRONMENT: from the view-space normal, as GX's texgen through GX_TEXMTX2 (LoadEnvTexMtx); without
    // normals (particles) UV 0, as SetupSlotTexGen does
    vec3 nv = normalize(mat3(uView) * n);
    vUvEnv = (uHasNormals != 0) ? vec2(nv.x * 0.5 + 0.5, -nv.y * 0.5 + 0.5) : vUv0;

    // GX's lit colour channel: ambient + each light's max(N.L, 0) (GX_DF_CLAMP) times its distance attenuation
    // (GX_AF_SPOT with the spot off), clamped, times the material colour; unlit, the material colour alone
    vec3 light = uAmbient;
    for (int i = 0; i < uNumLights; ++i)
    {
        vec3 L;
        float atten = 1.0;
        if (uLightPos[i].w > 0.5)
        {
            vec3 d = uLightPos[i].xyz - world.xyz;
            float dist = length(d);
            L = d / max(dist, 1e-6);
            atten = 1.0 / (1.0 + uLightAtten[i].x * dist + uLightAtten[i].y * dist * dist);
        }
        else
        {
            L = -uLightPos[i].xyz;
        }
        light += uLightColor[i] * (max(dot(n, L), 0.0) * atten);
    }
    vLit = (uLit != 0) ? vec4(uMatColor.rgb * clamp(light, 0.0, 1.0), uMatColor.a) : uMatColor;

    vColor = aColor;
    vWorldPos = world.xyz;
    vWorldNormal = n;
    vViewDepth = -(uView * world).z;
}
)";

static const char* kForwardFrag = R"(
in vec2 vUv0;
in vec2 vUv1;
in vec2 vUvEnv;
in vec4 vColor;
in vec4 vLit;
in vec3 vWorldPos;
in vec3 vWorldNormal;
in float vViewDepth;

out vec4 oColor;

uniform sampler2D uTex0;
uniform sampler2D uTex1;
uniform sampler2D uTex2;
uniform sampler2D uTex3;
uniform sampler2D uSceneTex;
uniform ivec4 uSlotMode;        // each slot's TEV mode, -1 for no stage
uniform ivec4 uSlotUv;          // 0, 1 or 2 (UV_MAP_ENVIRONMENT)
uniform int uWarpSlot;          // 0 for none
uniform float uWarpStrength;
uniform int uRefract;
uniform vec2 uInvFbSize;
uniform int uVertexColorMode;   // 0 none, 1 modulate, 2 texture blend
uniform int uUseVertexColor;
uniform int uBaked;
uniform int uUnlitBaked;
uniform float uAlphaScale;
uniform float uMatScale;
uniform float uColorScale;
uniform int uAlphaTest;         // 0 none, 1 masked, 2 band (keep outside), 3 band (keep inside)
uniform vec2 uAlphaRef;         // (0..255)
uniform int uSpecCount;
uniform vec3 uSpecDir[2];
uniform vec3 uSpecColor[2];
uniform float uShininess;
uniform vec3 uCameraPos;
uniform int uFogMode;           // 0 off, 1 linear, 2 exponential
uniform vec2 uFogRange;
uniform vec3 uFogColor;

vec2 SlotUv(int map, vec2 warp)
{
    return ((map == 2) ? vUvEnv : ((map == 1) ? vUv1 : vUv0)) + warp;
}

// One texture slot's TEV stage (GxUtils.cpp, ConfigTev). k: the stage's number among the slots drawn -- the first
// always replaces, and a texture blend reads the vertex colour's red, green, blue by it.
vec4 ApplySlot(vec4 prev, vec4 tex, int mode, int k)
{
    if (uVertexColorMode == 2)
    {
        // texture blend: mix(prev, tex, the channel); its alpha in is zero, as GX's
        float w = (k == 1) ? vColor.g : ((k == 2) ? vColor.b : vColor.r);
        vec3 base = (k == 0) ? vec3(0.0) : prev.rgb;
        return vec4(clamp(mix(base, tex.rgb, w), 0.0, 1.0), 0.0);
    }

    if (k == 0)
        mode = 0;

    vec4 c;
    if (mode == 1)                  // Modulate
        c = prev * tex;
    else if (mode == 2)             // Decal: the previous alpha through
        c = vec4(mix(prev.rgb, tex.rgb, tex.a), prev.a);
    else if (mode == 3)             // Add
        c = prev + tex;
    else if (mode == 4)             // SignedAdd (GX_TB_SUBHALF)
        c = prev + tex - 0.5;
    else if (mode == 5)             // Subtract
        c = prev - tex;
    else if (mode == 9)             // Contour: GX_TEV_COMP_R8_EQ, a band about a pixel wide here
    {
        float d = abs(prev.r - tex.a);
        float w = max(fwidth(prev.r), 0.5 / 255.0);
        float line = 1.0 - smoothstep(0.5 * w, 1.5 * w, d);
        c = vec4(prev.rgb + tex.rgb * line, prev.a);
    }
    else                            // Replace (and Interpolate, which GX draws as it)
        c = tex;

    return clamp(c, 0.0, 1.0);
}

void main()
{
    // A warp slot offsets the other slots' coordinates: (byte(G, B) - 128) / 256 * strength
    vec2 warp = vec2(0.0);
    if (uWarpSlot > 0)
    {
        vec2 wuv = SlotUv(uSlotUv[uWarpSlot], vec2(0.0));
        vec4 w = (uWarpSlot == 1) ? texture(uTex1, wuv) : ((uWarpSlot == 2) ? texture(uTex2, wuv) : texture(uTex3, wuv));
        warp = (floor(w.gb * 255.0 + 0.5) - 128.0) * (uWarpStrength / 256.0);
    }

    vec4 prev = vec4(1.0);
    int k = 0;
    if (uSlotMode.x >= 0)
    {
        // a refraction material's slot 0: the frame copied before the translucent draws, at this pixel's place
        vec4 t = (uRefract != 0) ? texture(uSceneTex, gl_FragCoord.xy * uInvFbSize + warp) : texture(uTex0, SlotUv(uSlotUv.x, warp));
        prev = ApplySlot(prev, t, uSlotMode.x, k);
        k++;
    }
    if (uSlotMode.y >= 0)
    {
        prev = ApplySlot(prev, texture(uTex1, SlotUv(uSlotUv.y, warp)), uSlotMode.y, k);
        k++;
    }
    if (uSlotMode.z >= 0)
    {
        prev = ApplySlot(prev, texture(uTex2, SlotUv(uSlotUv.z, warp)), uSlotMode.z, k);
        k++;
    }
    if (uSlotMode.w >= 0)
    {
        prev = ApplySlot(prev, texture(uTex3, SlotUv(uSlotUv.w, warp)), uSlotMode.w, k);
        k++;
    }

    // the vertex colour into a register: baked, the light it holds times the texture so far; else as it is
    vec4 reg0 = vec4(0.0);
    if (uUseVertexColor != 0)
    {
        if (uBaked != 0)
            reg0 = vec4(clamp(((uVertexColorMode != 2) ? vColor.rgb : vec3(vColor.a)) * prev.rgb, 0.0, 1.0), 0.0);
        else
            reg0 = vColor;
    }

    // the material stage: times the colour channel (lit or not; nothing when unlit with baked light)
    vec3 ras = (uUnlitBaked != 0) ? vec3(0.0) : vLit.rgb;
    prev.rgb = clamp(prev.rgb * ras * uMatScale, 0.0, 1.0);
    prev.a = clamp(prev.a * vLit.a * uAlphaScale, 0.0, 1.0);

    // specular, added: the Vulkan renderer's Phong lobe, per pixel
    if (uSpecCount > 0)
    {
        vec3 N = normalize(vWorldNormal);
        vec3 V = normalize(uCameraPos - vWorldPos);
        for (int i = 0; i < uSpecCount; ++i)
        {
            vec3 R = reflect(uSpecDir[i], N);
            prev.rgb += uSpecColor[i] * pow(max(dot(V, R), 0.0), uShininess);
        }
        prev.rgb = clamp(prev.rgb, 0.0, 1.0);
    }

    if (uUseVertexColor != 0)
    {
        if (uBaked != 0)
            prev.rgb = clamp(prev.rgb + reg0.rgb, 0.0, 1.0);
        else if (uVertexColorMode == 1)
            prev = clamp(prev * reg0, 0.0, 1.0);
        else if (uVertexColorMode == 2)
            prev = clamp(prev * reg0.a, 0.0, 1.0);
    }

    prev = clamp(prev * uColorScale, 0.0, 1.0);

    // GX's alpha compare, on the 8-bit alpha
    float a8 = floor(prev.a * 255.0 + 0.5);
    if (uAlphaTest == 1 && !(a8 > uAlphaRef.x))
        discard;
    if (uAlphaTest == 2 && !(a8 <= uAlphaRef.x || a8 >= uAlphaRef.y))
        discard;
    if (uAlphaTest == 3 && !(a8 > uAlphaRef.y && a8 < uAlphaRef.x))
        discard;

    // GX's fog: by the eye-space depth from start to end; exponential as GX_FOG_EXP's 1 - 2^(-8 x)
    if (uFogMode != 0)
    {
        float f = clamp((vViewDepth - uFogRange.x) / max(uFogRange.y - uFogRange.x, 1e-5), 0.0, 1.0);
        if (uFogMode == 2)
            f = 1.0 - exp2(-8.0 * f);
        prev.rgb = mix(prev.rgb, uFogColor, f);
    }

    oColor = prev;
}
)";

// One colour over a mesh's positions: shadow volumes, the projected shadows' silhouettes, debug draws.
static const char* kFlatVert = R"(
layout(location = 0) in vec3 aPosition;
uniform mat4 uWVP;
invariant gl_Position;
void main()
{
    gl_Position = OCT_CLIP(uWVP * vec4(aPosition, 1.0));
}
)";

static const char* kFlatFrag = R"(
uniform vec4 uColor;
out vec4 oColor;
void main()
{
    oColor = uColor;
}
)";

// A projected shadow's receiver drawn again over itself, its group's shadow texture laid straight down onto it,
// multiplying what's there. Only what's no higher than the cut, no lower than the range's lowest (where there is
// one), and not facing down -- elsewhere nothing (GX: its step textures' white).
static const char* kReceiverVert = R"(
layout(location = 0) in vec3 aPosition;
layout(location = 3) in vec3 aNormal;
uniform mat4 uWVP;
uniform mat4 uWorld;
uniform mat3 uNormalMtx;
out vec3 vWorldPos;
out float vNormalY;
invariant gl_Position;
void main()
{
    gl_Position = OCT_CLIP(uWVP * vec4(aPosition, 1.0));
    vWorldPos = (uWorld * vec4(aPosition, 1.0)).xyz;
    vec3 n = uNormalMtx * aNormal;
    vNormalY = (dot(n, n) > 0.0) ? normalize(n).y : 1.0;
}
)";

static const char* kReceiverFrag = R"(
in vec3 vWorldPos;
in float vNormalY;
uniform sampler2D uShadowTex;
uniform mat4 uShadowViewProj;
uniform vec4 uCut;              // (highest, lowest, has a lowest, has normals)
out vec4 oColor;
void main()
{
    if (vWorldPos.y > uCut.x || (uCut.z > 0.5 && vWorldPos.y < uCut.y) || (uCut.w > 0.5 && vNormalY <= -0.01))
        discard;
    vec4 p = uShadowViewProj * vec4(vWorldPos, 1.0);
    oColor = vec4(texture(uShadowTex, p.xy * 0.5 + 0.5).rgb, 1.0);
}
)";

// Widgets: positions in the interface's pixels (y down), through the widget's transform.
static const char* kUiVert = R"(
layout(location = 0) in vec2 aPosition;
layout(location = 1) in vec2 aUv;
layout(location = 4) in vec4 aColor;
uniform mat3 uTransform;
uniform vec2 uResolution;
out vec2 vUv;
out vec4 vColor;
void main()
{
    vec2 p = (uTransform * vec3(aPosition, 1.0)).xy;
    gl_Position = vec4(p.x / uResolution.x * 2.0 - 1.0, 1.0 - p.y / uResolution.y * 2.0, 0.0, 1.0);
    vUv = aUv;
    vColor = aColor;
}
)";

static const char* kUiFrag = R"(
in vec2 vUv;
in vec4 vColor;
uniform sampler2D uTex0;
uniform vec4 uColor;
out vec4 oColor;
void main()
{
    oColor = texture(uTex0, vUv) * vColor * uColor;
}
)";

static const char* kLineVert = R"(
layout(location = 0) in vec3 aPosition;
layout(location = 4) in vec4 aColor;
uniform mat4 uWVP;
out vec4 vColor;
void main()
{
    gl_Position = OCT_CLIP(uWVP * vec4(aPosition, 1.0));
    vColor = aColor;
}
)";

static const char* kLineFrag = R"(
in vec4 vColor;
out vec4 oColor;
void main()
{
    oColor = vColor;
}
)";

static const char* kUniformNames[GU_COUNT] =
{
    "uWVP", "uWorld", "uNormalMtx", "uView", "uUvOffsetScale", "uHasNormals", "uLit", "uMatColor", "uAmbient",
    "uNumLights", "uLightPos", "uLightColor", "uLightAtten", "uTex0", "uTex1", "uTex2", "uTex3", "uSceneTex",
    "uSlotMode", "uSlotUv", "uWarpSlot", "uWarpStrength", "uRefract", "uInvFbSize", "uVertexColorMode",
    "uUseVertexColor", "uBaked", "uUnlitBaked", "uAlphaScale", "uMatScale", "uColorScale", "uAlphaTest", "uAlphaRef",
    "uSpecCount", "uSpecDir", "uSpecColor", "uShininess", "uCameraPos", "uFogMode", "uFogRange", "uFogColor",
    "uColor", "uTransform", "uResolution",
    "uShadowTex", "uShadowViewProj", "uCut",
};
static_assert(sizeof(kUniformNames) / sizeof(kUniformNames[0]) == GU_COUNT, "a name for every GlUniform");

bool gGlClipControl = false;

static GLuint CompileShader(GLenum type, const char* body, const char* name)
{
    std::string src = "#version 430 core\n";
    src += gGlClipControl ? kClipNative : kClipFix;
    src += body;

    GLuint shader = glCreateShader(type);
    const char* text = src.c_str();
    glShaderSource(shader, 1, &text, nullptr);
    glCompileShader(shader);

    GLint ok = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok)
    {
        char log[1024] = {};
        glGetShaderInfoLog(shader, sizeof(log) - 1, nullptr, log);
        LogError("GL: %s %s shader failed to compile: %s", name, type == GL_VERTEX_SHADER ? "vertex" : "fragment", log);
        glDeleteShader(shader);
        return 0;
    }

    return shader;
}

static bool MakeProgram(GlProgram& program, const char* vert, const char* frag, const char* name)
{
    GLuint vs = CompileShader(GL_VERTEX_SHADER, vert, name);
    GLuint fs = CompileShader(GL_FRAGMENT_SHADER, frag, name);
    if (vs == 0 || fs == 0)
    {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return false;
    }

    GLuint id = glCreateProgram();
    glAttachShader(id, vs);
    glAttachShader(id, fs);
    glLinkProgram(id);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint ok = GL_FALSE;
    glGetProgramiv(id, GL_LINK_STATUS, &ok);
    if (!ok)
    {
        char log[1024] = {};
        glGetProgramInfoLog(id, sizeof(log) - 1, nullptr, log);
        LogError("GL: %s program failed to link: %s", name, log);
        glDeleteProgram(id);
        return false;
    }

    program.mId = id;
    for (uint32_t i = 0; i < GU_COUNT; ++i)
    {
        program.mLoc[i] = glGetUniformLocation(id, kUniformNames[i]);
    }

    // The samplers' texture units, fixed for good: slots 0-3 on units 0-3, the scene copy on 4.
    glUseProgram(id);
    if (program.mLoc[GU_TEX0] >= 0) glUniform1i(program.mLoc[GU_TEX0], 0);
    if (program.mLoc[GU_TEX1] >= 0) glUniform1i(program.mLoc[GU_TEX1], 1);
    if (program.mLoc[GU_TEX2] >= 0) glUniform1i(program.mLoc[GU_TEX2], 2);
    if (program.mLoc[GU_TEX3] >= 0) glUniform1i(program.mLoc[GU_TEX3], 3);
    if (program.mLoc[GU_SCENE_TEX] >= 0) glUniform1i(program.mLoc[GU_SCENE_TEX], 4);
    if (program.mLoc[GU_SHADOW_TEX] >= 0) glUniform1i(program.mLoc[GU_SHADOW_TEX], 0);
    glUseProgram(0);

    return true;
}

bool GlCreatePrograms()
{
    bool ok = true;
    ok = MakeProgram(gGlContext.mForward, kForwardVert, kForwardFrag, "Forward") && ok;
    ok = MakeProgram(gGlContext.mFlat, kFlatVert, kFlatFrag, "Flat") && ok;
    ok = MakeProgram(gGlContext.mReceiver, kReceiverVert, kReceiverFrag, "ProjShadowReceiver") && ok;
    ok = MakeProgram(gGlContext.mUi, kUiVert, kUiFrag, "UI") && ok;
    ok = MakeProgram(gGlContext.mLine, kLineVert, kLineFrag, "Line") && ok;
    return ok;
}

void GlDestroyPrograms()
{
    GlProgram* programs[] = { &gGlContext.mForward, &gGlContext.mFlat, &gGlContext.mReceiver, &gGlContext.mUi, &gGlContext.mLine };
    for (GlProgram* program : programs)
    {
        if (program->mId != 0)
        {
            glDeleteProgram(program->mId);
            program->mId = 0;
        }
    }
}

#endif
