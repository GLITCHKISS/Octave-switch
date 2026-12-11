#pragma once

// The OpenGL backend's own state (Nintendo Switch: mesa's nouveau driver through EGL). Only the GL files include
// this: it pulls glad in, which must come before anything else that would declare OpenGL.

#if API_GL

#include <glad/glad.h>

#include <stdint.h>
#include <vector>

#include "Maths.h"
#include "Constants.h"
#include "EngineTypes.h"
#include "Graphics/GraphicsTypes.h"

class World;
class Texture;
class MaterialLite;
class StaticMesh;

// Every uniform any of the programs has, by name: each program looks all of them up once (-1 where it has none),
// so a draw sets what it needs by this number without asking GL for names.
enum GlUniform
{
    // Forward (and the flat, receiver, UI and line programs' share of it)
    GU_WVP,
    GU_WORLD,
    GU_NORMAL_MTX,
    GU_VIEW,
    GU_UV_OFFSET_SCALE,
    GU_HAS_NORMALS,
    GU_LIT,
    GU_MAT_COLOR,
    GU_AMBIENT,
    GU_NUM_LIGHTS,
    GU_LIGHT_POS,
    GU_LIGHT_COLOR,
    GU_LIGHT_ATTEN,
    GU_TEX0,
    GU_TEX1,
    GU_TEX2,
    GU_TEX3,
    GU_SCENE_TEX,
    GU_SLOT_MODE,
    GU_SLOT_UV,
    GU_WARP_SLOT,
    GU_WARP_STRENGTH,
    GU_REFRACT,
    GU_INV_FB_SIZE,
    GU_VERTEX_COLOR_MODE,
    GU_USE_VERTEX_COLOR,
    GU_BAKED,
    GU_UNLIT_BAKED,
    GU_ALPHA_SCALE,
    GU_MAT_SCALE,
    GU_COLOR_SCALE,
    GU_ALPHA_TEST,
    GU_ALPHA_REF,
    GU_SPEC_COUNT,
    GU_SPEC_DIR,
    GU_SPEC_COLOR,
    GU_SHININESS,
    GU_CAMERA_POS,
    GU_FOG_MODE,
    GU_FOG_RANGE,
    GU_FOG_COLOR,

    // Flat / UI
    GU_COLOR,
    GU_TRANSFORM,
    GU_RESOLUTION,

    // Projected shadow receiver
    GU_SHADOW_TEX,
    GU_SHADOW_VIEW_PROJ,
    GU_CUT,

    GU_COUNT
};

struct GlProgram
{
    GLuint mId = 0;
    GLint mLoc[GU_COUNT] = {};
};

// A scene light as the GameCube's SetupLights loads it (GxUtils.cpp): its colour as the 8 bits GX holds, a point
// light's distance attenuation as GX_InitLightDistAttn(radius, 0.25, GX_DA_MEDIUM) makes it.
struct GlSceneLight
{
    LightData mData;
    glm::vec4 mPos = {};        // (xyz: a point light's world position, or the way a directional light shines; w 1 point, 0 directional)
    glm::vec3 mColor = {};
    glm::vec2 mAtten = {};      // (k1, k2 of 1 / (1 + k1 d + k2 d^2))
};

// GL state as last set, so a draw that sets what's already there costs nothing.
struct GlStateCache
{
    int32_t mBlend = -1;
    GLenum mSrcRgb = 0, mDstRgb = 0, mSrcA = 0, mDstA = 0, mEq = 0;
    int32_t mDepthTest = -1;
    int32_t mDepthWrite = -1;
    GLenum mDepthFunc = 0;
    int32_t mCull = -1;          // (0 none, else GL_BACK / GL_FRONT)
    int32_t mColorMask = -1;     // (bits: r 1, g 2, b 4, a 8)
    GLuint mProgram = 0;
    uint32_t mAttribsEnabled = 0xffffffff;
};

struct GlContext
{
    World* mWorld = nullptr;

    GlProgram mForward;
    GlProgram mFlat;
    GlProgram mReceiver;
    GlProgram mUi;
    GlProgram mLine;

    GLuint mVao = 0;

    // The stream buffer: what's drawn once and thrown away (quads, text, particles, lines) written one after another
    // into it, and when it's full, it's orphaned (glBufferData anew) and filled again from the start -- mesa writes
    // a part of a buffer never written since then without waiting for the GPU.
    GLuint mStreamBuffer = 0;
    uint32_t mStreamSize = 0;
    uint32_t mStreamOffset = 0;

    // The indices of quads (0 1 2, 2 1 3 a quad) for as many as were ever drawn at once: particles.
    GLuint mQuadIndexBuffer = 0;
    uint32_t mQuadIndexQuads = 0;

    // The scene's lights for this frame: the first MAX_LIGHTS_PER_DRAW that aren't black (GxUtils.cpp's SetupLights)
    uint32_t mNumSceneLights = 0;
    GlSceneLight mSceneLights[MAX_LIGHTS_PER_DRAW];

    // Fog (GFX_SetFog): 0 off, 1 linear, 2 exponential; eye depth start and end.
    int32_t mFogMode = 0;
    float mFogStart = 0.0f;
    float mFogEnd = 1.0f;
    glm::vec3 mFogColor = {};

    float mColorScale = 1.0f;
    float mInvColorScale = 1.0f;

    // The viewport and scissor as the engine gave them (y down from the top), and the framebuffer they're in.
    int32_t mViewport[4] = {};
    int32_t mScissor[4] = {};
    int32_t mFbWidth = 1280;
    int32_t mFbHeight = 720;

    RenderPassId mPass = RenderPassId::Count;
    PipelineConfig mPipeline = PipelineConfig::Forward;
    bool mMaterialsEnabled = false;

    // The frame copied for refraction materials (GFX_CopySceneColor): half the framebuffer's size.
    GLuint mSceneTex = 0;
    GLuint mSceneFbo = 0;
    int32_t mSceneWidth = 0;
    int32_t mSceneHeight = 0;
    bool mSceneValid = false;

    GlStateCache mState;
    uint32_t mErrorsLogged = 0;
};

extern GlContext gGlContext;

// GlShaders.cpp
extern bool gGlClipControl;     // (glClipControl found: 0..1 depth as Octave's matrices make it; set before GlCreatePrograms)
bool GlCreatePrograms();
void GlDestroyPrograms();

// GlUtils.cpp
void GlInvalidateState();
void GlUseProgram(const GlProgram& program);
void GlSetBlend(bool enable, GLenum srcRgb = GL_ONE, GLenum dstRgb = GL_ZERO, GLenum srcA = GL_ONE, GLenum dstA = GL_ZERO, GLenum eq = GL_FUNC_ADD);
void GlSetDepth(bool test, bool write, GLenum func = GL_LEQUAL);
void GlSetCull(GLenum mode);    // (0: none)
void GlSetColorMask(uint32_t mask);
void GlApplyViewport();
void GlApplyScissor();

// Vertex arrays (all through the one VAO). Attribute 0 position, 1 UV 0, 2 UV 1, 3 normal, 4 colour.
enum class GlLayout
{
    Vertex,         // Vertex (static meshes without colour, CPU-skinned meshes, text meshes)
    VertexColor,    // VertexColor
    Particle,       // VertexParticle
    UI,             // VertexUI
    Line,           // VertexLine
    Position,       // Vertex, position only (shadow volumes, silhouettes)
    PositionColor,  // VertexColor, position only
};
void GlBindVertices(GlLayout layout, GLuint buffer, uintptr_t offset, GLuint colorBuffer = 0);

// Writes data into the stream buffer (bound as GL_ARRAY_BUFFER), returning where it is in it.
uintptr_t GlStreamWrite(const void* data, uint32_t size);
// The shared quad index buffer, bound, with room for numQuads.
void GlBindQuadIndices(uint32_t numQuads);

void GlSetupLights();

// The forward program set up for a draw with a MaterialLite, as the GameCube's BindMaterial and SetupLightMask
// (GxUtils.cpp) make its TEV stages, channels, blending, depth, fog and culling.
struct GlDrawSetup
{
    MaterialLite* mMaterial = nullptr;
    glm::mat4 mWorld = glm::mat4(1.0f);
    uint8_t mLightingChannels = 0x01;
    bool mUseVertexColor = false;
    bool mBaked = false;
    bool mHasNormals = true;
};
void GlBindForward(const GlDrawSetup& setup);

void GlSetTransformUniforms(const GlProgram& program, const glm::mat4& world);
GLuint GlTextureName(Texture* texture);

void GlCheckErrors(const char* where);
void GlInstallDebugOutput();

#endif
