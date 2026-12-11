// The OpenGL backend (Nintendo Switch: mesa's nouveau driver through EGL, as libnx's own GL examples; API_GL). The
// game's look is tuned on the GameCube, so the GameCube renderer (Graphics/GX) is what this draws like: its lighting
// per vertex, its TEV stages, blend modes, alpha compare and fog (GlShaders.cpp, GlUtils.cpp's GlBindForward), its
// shadow volumes through the framebuffer's alpha, and its projected shadows. Widgets as GX draws them too.
#if API_GL

#include "Graphics/GL/GlTypes.h"

#include "Graphics/Graphics.h"
#include "Graphics/GraphicsTypes.h"

#include "Engine.h"
#include "Renderer.h"
#include "World.h"
#include "Log.h"
#include "Maths.h"
#include "EngineFeatures.h"
#include "Assets/Material.h"
#include "Assets/MaterialLite.h"
#include "Assets/StaticMesh.h"
#include "Assets/SkeletalMesh.h"
#include "Assets/Texture.h"
#include "Assets/Font.h"
#include "Nodes/3D/Camera3d.h"
#include "Nodes/3D/StaticMesh3d.h"
#include "Nodes/3D/SkeletalMesh3d.h"
#include "Nodes/3D/ShadowMesh3d.h"
#include "Nodes/3D/TextMesh3d.h"
#include "Nodes/3D/Particle3d.h"
#include "Nodes/Widgets/Quad.h"
#include "Nodes/Widgets/Text.h"
#include "Nodes/Widgets/Poly.h"

#include "System/Switch/SwitchInclude.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>

#include <string.h>
#include <vector>

GlContext gGlContext;

// glad here is GL 4.3 core with no extensions: glClipControl (4.5, ARB_clip_control) is looked up by hand.
#ifndef GL_ZERO_TO_ONE
#define GL_ZERO_TO_ONE 0x935F
#endif
typedef void (APIENTRYP PFN_glClipControl)(GLenum origin, GLenum depth);

// The stream buffer's size at first (it grows if a single write needs more).
static const uint32_t kStreamBufferSize = 4 * 1024 * 1024;

static EGLDisplay EglDisplay() { return (EGLDisplay)GetEngineState()->mSystem.mEglDisplay; }
static EGLSurface EglSurface() { return (EGLSurface)GetEngineState()->mSystem.mEglSurface; }

static World* CurrentWorld()
{
    return gGlContext.mWorld;
}

static Camera3D* ActiveCamera()
{
    return gGlContext.mWorld ? gGlContext.mWorld->GetActiveCamera() : nullptr;
}

static uint32_t PackColor(glm::vec4 c)
{
    c = glm::clamp(c, 0.0f, 1.0f);
    return uint32_t(c.r * 255.0f) | (uint32_t(c.g * 255.0f) << 8) | (uint32_t(c.b * 255.0f) << 16) | (uint32_t(c.a * 255.0f) << 24);
}

static bool InitEgl()
{
    SystemState& system = GetEngineState()->mSystem;

    EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (display == EGL_NO_DISPLAY)
    {
        LogError("EGL: no display (0x%x)", eglGetError());
        return false;
    }

    if (eglInitialize(display, nullptr, nullptr) == EGL_FALSE)
    {
        LogError("EGL: eglInitialize failed (0x%x)", eglGetError());
        return false;
    }

    if (eglBindAPI(EGL_OPENGL_API) == EGL_FALSE)
    {
        LogError("EGL: no desktop OpenGL (0x%x)", eglGetError());
        eglTerminate(display);
        return false;
    }

    // RGBA8 (the alpha is the shadow volumes' scratch, as the GameCube's EFB alpha) with depth 24 and stencil 8
    EGLConfig config;
    EGLint numConfigs = 0;
    static const EGLint kConfigAttribs[] =
    {
        EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_DEPTH_SIZE, 24,
        EGL_STENCIL_SIZE, 8,
        EGL_NONE
    };
    if (eglChooseConfig(display, kConfigAttribs, &config, 1, &numConfigs) == EGL_FALSE || numConfigs == 0)
    {
        LogError("EGL: no RGBA8 / depth 24 / stencil 8 config (0x%x)", eglGetError());
        eglTerminate(display);
        return false;
    }

    NWindow* window = nwindowGetDefault();
    nwindowSetDimensions(window, GetEngineState()->mWindowWidth, GetEngineState()->mWindowHeight);

    EGLSurface surface = eglCreateWindowSurface(display, config, (EGLNativeWindowType)window, nullptr);
    if (surface == EGL_NO_SURFACE)
    {
        LogError("EGL: eglCreateWindowSurface failed (0x%x)", eglGetError());
        eglTerminate(display);
        return false;
    }

    static const EGLint kContextAttribs[] =
    {
        EGL_CONTEXT_OPENGL_PROFILE_MASK_KHR, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT_KHR,
        EGL_CONTEXT_MAJOR_VERSION_KHR, 4,
        EGL_CONTEXT_MINOR_VERSION_KHR, 3,
        EGL_NONE
    };
    EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, kContextAttribs);
    if (context == EGL_NO_CONTEXT)
    {
        LogError("EGL: no OpenGL 4.3 core context (0x%x)", eglGetError());
        eglDestroySurface(display, surface);
        eglTerminate(display);
        return false;
    }

    eglMakeCurrent(display, surface, surface, context);
    eglSwapInterval(display, 1);    // (vsync: one frame a retrace at most)

    system.mEglDisplay = display;
    system.mEglSurface = surface;
    system.mEglContext = context;
    return true;
}

// glClipControl where the context has it (4.5, or ARB_clip_control): GL then takes the 0..1 depth Octave's matrices
// make as it is. Else the shaders stretch it (GlShaders.cpp, OCT_CLIP).
static bool InitClipControl()
{
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    bool supported = (major > 4) || (major == 4 && minor >= 5);

    GLint numExt = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &numExt);
    for (GLint i = 0; i < numExt && !supported; ++i)
    {
        const char* ext = (const char*)glGetStringi(GL_EXTENSIONS, GLuint(i));
        supported = (ext != nullptr && strcmp(ext, "GL_ARB_clip_control") == 0);
    }

    PFN_glClipControl clipControl = (PFN_glClipControl)eglGetProcAddress("glClipControl");
    if (!supported || clipControl == nullptr)
        return false;

    while (glGetError() != GL_NO_ERROR) {}
    clipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
    return glGetError() == GL_NO_ERROR;
}

void GFX_Initialize()
{
    LogDebug("GFX_Initialize (OpenGL)");
    GlContext& ctx = gGlContext;

    if (!InitEgl())
        return;

    if (!gladLoadGL())
    {
        LogError("GL: gladLoadGL failed");
        return;
    }

    GlInstallDebugOutput();

    LogDebug("GL: %s / %s / GLSL %s", (const char*)glGetString(GL_RENDERER), (const char*)glGetString(GL_VERSION),
             (const char*)glGetString(GL_SHADING_LANGUAGE_VERSION));

    gGlClipControl = InitClipControl();
    LogDebug("GL: depth 0..1 %s", gGlClipControl ? "by glClipControl" : "stretched in the shaders (no glClipControl)");

    ctx.mFbWidth = int32_t(GetEngineState()->mWindowWidth);
    ctx.mFbHeight = int32_t(GetEngineState()->mWindowHeight);
    ctx.mViewport[2] = ctx.mScissor[2] = ctx.mFbWidth;
    ctx.mViewport[3] = ctx.mScissor[3] = ctx.mFbHeight;

    glGenVertexArrays(1, &ctx.mVao);
    glBindVertexArray(ctx.mVao);

    glGenBuffers(1, &ctx.mStreamBuffer);
    glBindBuffer(GL_ARRAY_BUFFER, ctx.mStreamBuffer);
    ctx.mStreamSize = kStreamBufferSize;
    ctx.mStreamOffset = 0;
    glBufferData(GL_ARRAY_BUFFER, ctx.mStreamSize, nullptr, GL_STREAM_DRAW);

    glGenBuffers(1, &ctx.mQuadIndexBuffer);
    GlBindQuadIndices(256);

    if (!GlCreatePrograms())
    {
        LogError("GL: the shaders failed: nothing will be drawn right");
    }

    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glFrontFace(GL_CCW);
    glEnable(GL_SCISSOR_TEST);
    glDisable(GL_DITHER);

    GlInvalidateState();
    GlCheckErrors("GFX_Initialize");
    LogDebug("GL: ready, %dx%d", ctx.mFbWidth, ctx.mFbHeight);
}

void GFX_Shutdown()
{
    GlContext& ctx = gGlContext;
    SystemState& system = GetEngineState()->mSystem;
    if (system.mEglDisplay == nullptr)
        return;

    GlDestroyPrograms();
    if (ctx.mStreamBuffer) glDeleteBuffers(1, &ctx.mStreamBuffer);
    if (ctx.mQuadIndexBuffer) glDeleteBuffers(1, &ctx.mQuadIndexBuffer);
    if (ctx.mVao) glDeleteVertexArrays(1, &ctx.mVao);
    if (ctx.mSceneFbo) glDeleteFramebuffers(1, &ctx.mSceneFbo);
    if (ctx.mSceneTex) glDeleteTextures(1, &ctx.mSceneTex);

    EGLDisplay display = EglDisplay();
    eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (system.mEglContext) eglDestroyContext(display, (EGLContext)system.mEglContext);
    if (system.mEglSurface) eglDestroySurface(display, EglSurface());
    eglTerminate(display);
    system.mEglDisplay = nullptr;
    system.mEglSurface = nullptr;
    system.mEglContext = nullptr;
}

void GFX_BeginFrame()
{
    GlContext& ctx = gGlContext;
    ctx.mWorld = Renderer::Get()->GetCurrentWorld();
    ctx.mSceneValid = false;
    ctx.mColorScale = Renderer::Get()->GetColorScale();
    ctx.mInvColorScale = Renderer::Get()->GetColorScaleInverse();

    GlSetupLights();
}

void GFX_EndFrame()
{
    if (EglDisplay() == nullptr)
        return;

    // The framebuffer's alpha (the shadow volumes' scratch, cleared to 0) made opaque before it's shown, whatever
    // the compositor makes of it.
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    GlSetColorMask(0x8);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);

    GlCheckErrors("frame");
    eglSwapBuffers(EglDisplay(), EglSurface());

    // (said once, so a log shows frames getting to the screen -- and any GL error before it, above)
    static uint32_t sFramesShown = 0;
    if (++sFramesShown == 60)
    {
        LogDebug("GL: 60 frames shown, %u GL errors or warnings logged", gGlContext.mErrorsLogged);
    }
}

void GFX_BeginScreen(uint32_t screenIndex)
{
}

void GFX_BeginView(uint32_t viewIndex)
{
    // The whole framebuffer cleared: the clear colour, alpha 0 (the shadow volumes' marks start clear), depth 1.
    glm::vec4 clearColor = Renderer::Get()->GetClearColor();
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    GlSetColorMask(0xf);
    GlSetDepth(true, true, GL_LEQUAL);
    glClearColor(clearColor.r, clearColor.g, clearColor.b, 0.0f);
    glClearDepthf(1.0f);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
}

bool GFX_ShouldCullLights()
{
    // (as the GameCube: every light gathered, the first eight that aren't black used -- GlSetupLights)
    return false;
}

void GFX_BeginRenderPass(RenderPassId renderPassId)
{
    GlContext& ctx = gGlContext;
    ctx.mPass = renderPassId;

    switch (renderPassId)
    {
    case RenderPassId::Forward:
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        GlSetCull(GL_BACK);
        GlSetDepth(true, true, GL_LEQUAL);
        GlSetBlend(false);
        GlSetColorMask(0x7);
        break;
    case RenderPassId::Ui:
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        GlSetCull(0);
        GlSetDepth(false, false);
        GlSetBlend(true, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
        GlSetColorMask(0x7);
        break;
    default:
        // (Clear: GFX_BeginView cleared it all already)
        break;
    }
}

void GFX_EndRenderPass()
{
}

void GFX_SetPipelineState(PipelineConfig config)
{
    gGlContext.mPipeline = config;
}

void GFX_SetViewport(int32_t x, int32_t y, int32_t width, int32_t height, bool handlePrerotation)
{
    GlContext& ctx = gGlContext;
    ctx.mViewport[0] = x;
    ctx.mViewport[1] = y;
    ctx.mViewport[2] = width;
    ctx.mViewport[3] = height;
    GlApplyViewport();
}

void GFX_SetScissor(int32_t x, int32_t y, int32_t width, int32_t height, bool handlePrerotation)
{
    GlContext& ctx = gGlContext;
    ctx.mScissor[0] = x;
    ctx.mScissor[1] = y;
    ctx.mScissor[2] = width;
    ctx.mScissor[3] = height;
    GlApplyScissor();
}

// GL's framebuffer is y up, as these are (no flip, unlike Vulkan's); their depth is 0..1 (GLM_FORCE_DEPTH_ZERO_TO_ONE),
// which glClipControl takes as it is (or the shaders stretch: OCT_CLIP).
glm::mat4 GFX_MakePerspectiveMatrix(float fovyDegrees, float aspectRatio, float zNear, float zFar)
{
    return glm::perspective(glm::radians(fovyDegrees), aspectRatio, zNear, zFar);
}

glm::mat4 GFX_MakeOrthographicMatrix(float left, float right, float bottom, float top, float zNear, float zFar)
{
    return glm::ortho(left, right, bottom, top, zNear, zFar);
}

void GFX_SetFog(const FogSettings& fogSettings)
{
    // As the GameCube's GX_SetFog: linear or exponential over the eye depth from near to far, its colour's alpha not
    // used. None without a camera.
    GlContext& ctx = gGlContext;
    bool on = fogSettings.mEnabled && ActiveCamera() != nullptr;
    ctx.mFogMode = on ? ((fogSettings.mDensityFunc == FogDensityFunc::Exponential) ? 2 : 1) : 0;
    ctx.mFogStart = fogSettings.mNear;
    ctx.mFogEnd = fogSettings.mFar;
    glm::vec3 c = glm::clamp(glm::vec3(fogSettings.mColor), 0.0f, 1.0f);
    ctx.mFogColor = glm::vec3(float(uint8_t(c.r * 255.0f)), float(uint8_t(c.g * 255.0f)), float(uint8_t(c.b * 255.0f))) / 255.0f;
}

void GFX_DrawLines(const std::vector<Line>& lines)
{
    Camera3D* camera = ActiveCamera();
    if (lines.empty() || camera == nullptr)
        return;

    std::vector<VertexLine> verts(lines.size() * 2);
    for (uint32_t i = 0; i < lines.size(); ++i)
    {
        uint32_t color = PackColor(lines[i].mColor);
        verts[i * 2 + 0].mPosition = lines[i].mStart;
        verts[i * 2 + 0].mColor = color;
        verts[i * 2 + 1].mPosition = lines[i].mEnd;
        verts[i * 2 + 1].mColor = color;
    }

    const GlProgram& prog = gGlContext.mLine;
    GlUseProgram(prog);
    glm::mat4 viewProj = camera->GetViewProjectionMatrix();
    glUniformMatrix4fv(prog.mLoc[GU_WVP], 1, GL_FALSE, &viewProj[0][0]);

    GlSetBlend(false);
    GlSetDepth(true, false, GL_LESS);
    GlSetCull(0);
    GlSetColorMask(0x7);

    uintptr_t offset = GlStreamWrite(verts.data(), uint32_t(verts.size() * sizeof(VertexLine)));
    GlBindVertices(GlLayout::Line, gGlContext.mStreamBuffer, offset);
    glDrawArrays(GL_LINES, 0, GLsizei(verts.size()));
}

void GFX_DrawFullscreen()
{
}

void GFX_ResizeWindow()
{
}

void GFX_Reset()
{
}

Node3D* GFX_ProcessHitCheck(World* world, int32_t x, int32_t y, uint32_t* outInstance)
{
    return nullptr;
}

uint32_t GFX_GetNumViews()
{
    return 1;
}

void GFX_SetFrameRate(int32_t frameRate)
{
}

void GFX_PathTrace()
{
}

void GFX_BeginLightBake()
{
}

void GFX_UpdateLightBake()
{
}

void GFX_EndLightBake()
{
}

bool GFX_IsLightBakeInProgress()
{
    return false;
}

float GFX_GetLightBakeProgress()
{
    return 0.0f;
}

void GFX_EnableMaterials(bool enable)
{
    gGlContext.mMaterialsEnabled = enable;
}

void GFX_CopySceneColor()
{
    // The frame so far (the opaque draws), halved, for refraction materials to show (GlBindForward, slot 0) -- as the
    // GameCube's half-size EFB copy.
    GlContext& ctx = gGlContext;
    int32_t w = glm::max(ctx.mFbWidth / 2, 1);
    int32_t h = glm::max(ctx.mFbHeight / 2, 1);

    if (ctx.mSceneTex == 0 || ctx.mSceneWidth != w || ctx.mSceneHeight != h)
    {
        if (ctx.mSceneTex) glDeleteTextures(1, &ctx.mSceneTex);
        if (ctx.mSceneFbo) glDeleteFramebuffers(1, &ctx.mSceneFbo);

        glGenTextures(1, &ctx.mSceneTex);
        glBindTexture(GL_TEXTURE_2D, ctx.mSceneTex);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        glGenFramebuffers(1, &ctx.mSceneFbo);
        glBindFramebuffer(GL_FRAMEBUFFER, ctx.mSceneFbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, ctx.mSceneTex, 0);
        ctx.mSceneWidth = w;
        ctx.mSceneHeight = h;
    }

    // (the blit honours the scissor: off for it)
    glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, ctx.mSceneFbo);
    glBlitFramebuffer(0, 0, ctx.mFbWidth, ctx.mFbHeight, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glEnable(GL_SCISSOR_TEST);
    ctx.mSceneValid = true;
}

void GFX_BeginGpuTimestamp(const char* name)
{
}

void GFX_EndGpuTimestamp(const char* name)
{
}

// Texture
static void ApplySamplerState(Texture* texture, uint32_t levels)
{
    const bool nearest = (texture->GetFilterType() == FilterType::Nearest);
    const bool mipped = (levels > 1);

    // (mipmapped and linear: the two nearest levels blended, GX_LIN_MIP_LIN, as the GameCube's default)
    GLint minFilter = nearest ? (mipped ? GL_NEAREST_MIPMAP_NEAREST : GL_NEAREST) : (mipped ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, minFilter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, nearest ? GL_NEAREST : GL_LINEAR);

    GLint wrap = GL_REPEAT;
    switch (texture->GetWrapMode())
    {
    case WrapMode::Clamp: wrap = GL_CLAMP_TO_EDGE; break;
    case WrapMode::Mirror: wrap = GL_MIRRORED_REPEAT; break;
    case WrapMode::Repeat:
    default: wrap = GL_REPEAT; break;
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, GLint(levels - 1));
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_LOD_BIAS, texture->GetLodBias());
}

static uint32_t TextureLevels(Texture* texture)
{
    if (!texture->IsMipmapped())
        return 1;

    uint32_t levels = texture->GetMipLevels();
    if (levels <= 1)
    {
        // (mipmapped with no count of its own: the whole chain)
        uint32_t size = glm::max(texture->GetWidth(), texture->GetHeight());
        levels = 1;
        while (size > 1)
        {
            size >>= 1;
            levels++;
        }
    }
    return levels;
}

static void UploadMips(Texture* texture, uint32_t levels)
{
    if (levels <= 1)
        return;

    glGenerateMipmap(GL_TEXTURE_2D);

    // its own mip levels laid over the made ones (level 1 on, RGBA8, one after another), as the Vulkan renderer's
    const std::vector<uint8_t>& custom = texture->GetCustomMips();
    size_t offset = 0;
    for (uint32_t level = 1; level < levels; ++level)
    {
        uint32_t w = glm::max(texture->GetWidth() >> level, 1u);
        uint32_t h = glm::max(texture->GetHeight() >> level, 1u);
        size_t size = size_t(w) * h * 4;
        if (offset + size > custom.size())
            break;
        glTexSubImage2D(GL_TEXTURE_2D, GLint(level), 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, custom.data() + offset);
        offset += size;
    }
}

void GFX_CreateTextureResource(Texture* texture, std::vector<uint8_t>& data)
{
    TextureResource* resource = texture->GetResource();
    uint32_t width = texture->GetWidth();
    uint32_t height = texture->GetHeight();
    if (width == 0 || height == 0)
        return;

    // Raw RGBA8 here (the Switch doesn't cook its textures: Texture.cpp, UseCookedTextures). A YUV texture is the
    // GameCube's own (video planes it points at): made as RGBA8 all the same, so it draws as something.
    uint32_t levels = TextureLevels(texture);

    glGenTextures(1, &resource->mTexture);
    glBindTexture(GL_TEXTURE_2D, resource->mTexture);
    glTexStorage2D(GL_TEXTURE_2D, GLsizei(levels), GL_RGBA8, width, height);

    const size_t size = size_t(width) * height * 4;
    if (data.size() >= size)
    {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, data.data());
    }
    else
    {
        // (a dynamic texture before its first pixels, or missing ones: clear)
        std::vector<uint8_t> clear(size, 0);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, clear.data());
    }

    UploadMips(texture, levels);
    ApplySamplerState(texture, levels);
}

void GFX_DestroyTextureResource(Texture* texture)
{
    TextureResource* resource = texture->GetResource();
    if (resource->mTexture != 0)
    {
        glDeleteTextures(1, &resource->mTexture);
        resource->mTexture = 0;
    }
}

void GFX_UpdateTextureResourcePixels(Texture* texture, const uint8_t* rgba8)
{
    TextureResource* resource = texture->GetResource();
    if (resource->mTexture == 0 || rgba8 == nullptr)
        return;

    glBindTexture(GL_TEXTURE_2D, resource->mTexture);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, texture->GetWidth(), texture->GetHeight(), GL_RGBA, GL_UNSIGNED_BYTE, rgba8);
    uint32_t levels = TextureLevels(texture);
    if (levels > 1)
        glGenerateMipmap(GL_TEXTURE_2D);
}

void GFX_SetTextureResourceData(Texture* texture, uint8_t* const* planes)
{
    // (GameCube/Wii only: GL textures take new pixels through GFX_UpdateTextureResourcePixels)
}

// Material
void GFX_CreateMaterialResource(Material* material)
{
}

void GFX_DestroyMaterialResource(Material* material)
{
}

// StaticMesh
void GFX_CreateStaticMeshResource(StaticMesh* staticMesh, bool hasColor, uint32_t numVertices, void* vertices, uint32_t numIndices, IndexType* indices)
{
    StaticMeshResource* resource = staticMesh->GetResource();
    resource->mHasColor = hasColor;
    resource->mNumIndices = 0;

    if (numVertices == 0 || vertices == nullptr || numIndices == 0 || indices == nullptr)
        return;

    const size_t vertexSize = hasColor ? sizeof(VertexColor) : sizeof(Vertex);

    glGenBuffers(1, &resource->mVertexBuffer);
    glBindBuffer(GL_ARRAY_BUFFER, resource->mVertexBuffer);
    glBufferData(GL_ARRAY_BUFFER, numVertices * vertexSize, vertices, GL_STATIC_DRAW);

    glGenBuffers(1, &resource->mIndexBuffer);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, resource->mIndexBuffer);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, numIndices * sizeof(IndexType), indices, GL_STATIC_DRAW);

    resource->mNumIndices = numIndices;
}

void GFX_DestroyStaticMeshResource(StaticMesh* staticMesh)
{
    StaticMeshResource* resource = staticMesh->GetResource();
    if (resource->mVertexBuffer) glDeleteBuffers(1, &resource->mVertexBuffer);
    if (resource->mIndexBuffer) glDeleteBuffers(1, &resource->mIndexBuffer);
    resource->mVertexBuffer = 0;
    resource->mIndexBuffer = 0;
    resource->mNumIndices = 0;
}

// SkeletalMesh
void GFX_CreateSkeletalMeshResource(SkeletalMesh* skeletalMesh, uint32_t numVertices, VertexSkinned* vertices, uint32_t numIndices, IndexType* indices)
{
    // Only the indices: every skeletal mesh is skinned on the CPU (GFX_IsCpuSkinningRequired), its component's own
    // vertex buffer drawn with them.
    SkeletalMeshResource* resource = skeletalMesh->GetResource();
    resource->mNumIndices = 0;
    if (numIndices == 0 || indices == nullptr)
        return;

    glGenBuffers(1, &resource->mIndexBuffer);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, resource->mIndexBuffer);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, numIndices * sizeof(IndexType), indices, GL_STATIC_DRAW);
    resource->mNumIndices = numIndices;
}

void GFX_DestroySkeletalMeshResource(SkeletalMesh* skeletalMesh)
{
    SkeletalMeshResource* resource = skeletalMesh->GetResource();
    if (resource->mVertexBuffer) glDeleteBuffers(1, &resource->mVertexBuffer);
    if (resource->mIndexBuffer) glDeleteBuffers(1, &resource->mIndexBuffer);
    resource->mVertexBuffer = 0;
    resource->mIndexBuffer = 0;
    resource->mNumIndices = 0;
}

// StaticMeshComp
void GFX_CreateStaticMeshCompResource(StaticMesh3D* staticMeshComp)
{
}

void GFX_DestroyStaticMeshCompResource(StaticMesh3D* staticMeshComp)
{
    StaticMeshCompResource* resource = staticMeshComp->GetResource();
    if (resource->mColorVertexBuffer) glDeleteBuffers(1, &resource->mColorVertexBuffer);
    resource->mColorVertexBuffer = 0;
    resource->mNumColors = 0;
}

void GFX_UpdateStaticMeshCompResourceColors(StaticMesh3D* staticMeshComp)
{
    StaticMeshCompResource* resource = staticMeshComp->GetResource();
    const std::vector<uint32_t>& colors = staticMeshComp->GetInstanceColors();

    if (colors.empty())
    {
        GFX_DestroyStaticMeshCompResource(staticMeshComp);
        return;
    }

    if (resource->mColorVertexBuffer == 0)
        glGenBuffers(1, &resource->mColorVertexBuffer);

    glBindBuffer(GL_ARRAY_BUFFER, resource->mColorVertexBuffer);
    glBufferData(GL_ARRAY_BUFFER, colors.size() * sizeof(uint32_t), colors.data(), GL_STATIC_DRAW);
    resource->mNumColors = uint32_t(colors.size());
}

// A mesh in one flat colour as lines: the wireframe and collision debug views (GFX_SetPipelineState).
static void DrawFlatWire(GLuint vertexBuffer, bool hasColor, GLuint indexBuffer, uint32_t numIndices, const glm::mat4& world, glm::vec4 color)
{
    const GlProgram& prog = gGlContext.mFlat;
    GlUseProgram(prog);
    GlSetTransformUniforms(prog, world);
    glUniform4fv(prog.mLoc[GU_COLOR], 1, &color[0]);
    GlSetBlend(false);
    GlSetDepth(true, false, GL_LEQUAL);
    GlSetCull(0);
    GlSetColorMask(0x7);

    GlBindVertices(hasColor ? GlLayout::PositionColor : GlLayout::Position, vertexBuffer, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexBuffer);

    glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
    glDrawElements(GL_TRIANGLES, GLsizei(numIndices), GL_UNSIGNED_INT, nullptr);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
}

static bool WireframePipeline()
{
    PipelineConfig p = gGlContext.mPipeline;
    return !gGlContext.mMaterialsEnabled && (p == PipelineConfig::Wireframe || p == PipelineConfig::Collision);
}

void GFX_DrawStaticMeshComp(StaticMesh3D* staticMeshComp, StaticMesh* meshOverride)
{
    StaticMesh* mesh = meshOverride ? meshOverride : staticMeshComp->GetStaticMesh();
    if (mesh == nullptr || CurrentWorld() == nullptr)
        return;

    StaticMeshResource* meshResource = mesh->GetResource();
    if (meshResource->mVertexBuffer == 0 || meshResource->mNumIndices == 0)
        return;

    if (WireframePipeline())
    {
        DrawFlatWire(meshResource->mVertexBuffer, meshResource->mHasColor, meshResource->mIndexBuffer, meshResource->mNumIndices,
                     staticMeshComp->GetRenderTransform(), glm::vec4(0.25f, 0.25f, 1.0f, 1.0f));
        return;
    }

    // Instance colours (baked light, painted colours) take the place of the mesh's own, one a vertex
    StaticMeshCompResource* compResource = staticMeshComp->GetResource();
    const bool hasInstanceColors = staticMeshComp->HasInstanceColors() && compResource->mColorVertexBuffer != 0 &&
                                   compResource->mNumColors >= mesh->GetNumVertices();
    const bool hasColor = meshResource->mHasColor || hasInstanceColors;

    GlDrawSetup setup;
    setup.mMaterial = Material::AsLite(staticMeshComp->GetMaterial());
    setup.mWorld = staticMeshComp->GetRenderTransform();
    setup.mLightingChannels = staticMeshComp->GetLightingChannels();
    setup.mUseVertexColor = hasColor;
    setup.mBaked = staticMeshComp->HasBakedLighting();
    setup.mHasNormals = true;
    GlBindForward(setup);

    GlBindVertices(meshResource->mHasColor ? GlLayout::VertexColor : GlLayout::Vertex, meshResource->mVertexBuffer, 0,
                   hasInstanceColors ? compResource->mColorVertexBuffer : 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, meshResource->mIndexBuffer);
    glDrawElements(GL_TRIANGLES, GLsizei(meshResource->mNumIndices), GL_UNSIGNED_INT, nullptr);
}

// SkeletalMeshComp
void GFX_CreateSkeletalMeshCompResource(SkeletalMesh3D* skeletalMeshComp)
{
}

void GFX_DestroySkeletalMeshCompResource(SkeletalMesh3D* skeletalMeshComp)
{
#if OCT_SKELETAL
    SkeletalMeshCompResource* resource = skeletalMeshComp->GetResource();
    if (resource->mVertexBuffer) glDeleteBuffers(1, &resource->mVertexBuffer);
    resource->mVertexBuffer = 0;
    resource->mNumVertices = 0;
#endif
}

void GFX_ReallocateSkeletalMeshCompVertexBuffer(SkeletalMesh3D* skeletalMeshComp, uint32_t numVertices)
{
#if OCT_SKELETAL
    SkeletalMeshCompResource* resource = skeletalMeshComp->GetResource();
    if (resource->mVertexBuffer == 0)
        glGenBuffers(1, &resource->mVertexBuffer);

    glBindBuffer(GL_ARRAY_BUFFER, resource->mVertexBuffer);
    glBufferData(GL_ARRAY_BUFFER, numVertices * sizeof(Vertex), nullptr, GL_STREAM_DRAW);
    resource->mNumVertices = 0;
#endif
}

void GFX_UpdateSkeletalMeshCompVertexBuffer(SkeletalMesh3D* skeletalMeshComp, const std::vector<CpuSkinnedVertex>& skinnedVertices)
{
#if OCT_SKELETAL
    SkeletalMeshCompResource* resource = skeletalMeshComp->GetResource();
    if (skinnedVertices.empty())
        return;

    if (resource->mVertexBuffer == 0)
        glGenBuffers(1, &resource->mVertexBuffer);

    // New storage each time (orphaned): the GPU may still be drawing last frame's from the old.
    glBindBuffer(GL_ARRAY_BUFFER, resource->mVertexBuffer);
    glBufferData(GL_ARRAY_BUFFER, skinnedVertices.size() * sizeof(CpuSkinnedVertex), skinnedVertices.data(), GL_STREAM_DRAW);
    resource->mNumVertices = uint32_t(skinnedVertices.size());
#endif
}

void GFX_DrawSkeletalMeshComp(SkeletalMesh3D* skeletalMeshComp)
{
#if OCT_SKELETAL
    SkeletalMesh* mesh = skeletalMeshComp->GetSkeletalMesh();
    if (mesh == nullptr || CurrentWorld() == nullptr)
        return;

    SkeletalMeshCompResource* resource = skeletalMeshComp->GetResource();
    SkeletalMeshResource* meshResource = mesh->GetResource();
    if (resource->mVertexBuffer == 0 || resource->mNumVertices < mesh->GetNumVertices() || meshResource->mNumIndices == 0)
        return;

    if (WireframePipeline())
    {
        DrawFlatWire(resource->mVertexBuffer, false, meshResource->mIndexBuffer, meshResource->mNumIndices,
                     skeletalMeshComp->GetRenderTransform(), glm::vec4(0.25f, 0.25f, 1.0f, 1.0f));
        return;
    }

    GlDrawSetup setup;
    setup.mMaterial = Material::AsLite(skeletalMeshComp->GetMaterial());
    setup.mWorld = skeletalMeshComp->GetRenderTransform();
    setup.mLightingChannels = skeletalMeshComp->GetLightingChannels();
    setup.mUseVertexColor = false;
    setup.mBaked = false;
    setup.mHasNormals = true;
    GlBindForward(setup);

    GlBindVertices(GlLayout::Vertex, resource->mVertexBuffer, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, meshResource->mIndexBuffer);
    glDrawElements(GL_TRIANGLES, GLsizei(meshResource->mNumIndices), GL_UNSIGNED_INT, nullptr);
#endif
}

bool GFX_IsCpuSkinningRequired(SkeletalMesh3D* skeletalMeshComp)
{
    // Always on the CPU: the skinned vertices are drawn as a static mesh's (the simplest path, and the one the
    // projected shadows' silhouettes draw from too).
#if OCT_SKELETAL
    return skeletalMeshComp->GetSkeletalMesh() != nullptr;
#else
    return false;
#endif
}

// ShadowMeshComp
void GFX_DrawShadowMeshComp(ShadowMesh3D* shadowMeshComp)
{
    // As the GameCube's: a closed volume darkens what lies inside it, the framebuffer's alpha the scratch.
    StaticMesh* mesh = shadowMeshComp->GetStaticMesh();
    if (mesh == nullptr || CurrentWorld() == nullptr)
        return;

    StaticMeshResource* res = mesh->GetResource();
    if (res->mVertexBuffer == 0 || res->mNumIndices == 0)
        return;

    glm::vec4 shadowColor = glm::clamp(CurrentWorld()->GetShadowColor(), 0.0f, 1.0f);

    const GlProgram& prog = gGlContext.mFlat;
    GlUseProgram(prog);
    GlSetTransformUniforms(prog, shadowMeshComp->GetRenderTransform());

    GlBindVertices(res->mHasColor ? GlLayout::PositionColor : GlLayout::Position, res->mVertexBuffer, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, res->mIndexBuffer);
    const GLsizei count = GLsizei(res->mNumIndices);

    // (1) Back faces behind what's drawn: the shadow's opacity into the alpha.
    glUniform4fv(prog.mLoc[GU_COLOR], 1, &shadowColor[0]);
    GlSetCull(GL_FRONT);
    GlSetDepth(true, false, GL_GREATER);
    GlSetBlend(false);
    GlSetColorMask(0x8);
    glDrawElements(GL_TRIANGLES, count, GL_UNSIGNED_INT, nullptr);

    // (2) Front faces in front of it: the shadow colour by that alpha, and the mark cleared as it's darkened (a
    // pixel inside several overlapping volumes darkened once).
    GlSetCull(GL_BACK);
    GlSetDepth(true, false, GL_LEQUAL);
    GlSetBlend(true, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA, GL_ZERO, GL_ZERO);
    GlSetColorMask(0xf);
    glDrawElements(GL_TRIANGLES, count, GL_UNSIGNED_INT, nullptr);

    // (3) The alpha cleared over the whole volume.
    glm::vec4 clearAlpha(0.0f);
    glUniform4fv(prog.mLoc[GU_COLOR], 1, &clearAlpha[0]);
    GlSetDepth(false, false);
    GlSetBlend(false);
    GlSetColorMask(0x8);
    glDrawElements(GL_TRIANGLES, count, GL_UNSIGNED_INT, nullptr);

    GlSetColorMask(0x7);
}

// Projected shadows, as the GameCube's (GFX_RenderProjectedShadowMap / GFX_DrawProjectedShadowReceivers in
// Graphics_GX.cpp, which is the reference): the casters in groups -- a caster worn by another goes with its wearer,
// the others into the first group whose box their own fits in, else a group of their own, up to twelve -- each group
// its silhouette in one flat grey over white, from an orthographic camera straight above it, into a small texture of
// its own before the forward pass; then each receiver under a group's box drawn again inside the forward pass with
// that texture laid straight down onto it, multiplying what's there, only where it's the surface seen (depth LEQUAL).
static const uint32_t kProjShadowRes = 128;
static const uint32_t kMaxProjShadows = 12;
static const float kProjShadowAboveFeet = 0.3f;

struct GlProjShadow
{
    GLuint mTex = 0;
    GLuint mFbo = 0;
    glm::mat4 mViewProj = glm::mat4(1.0f);
    float mHalf = 1.0f;
    glm::vec3 mCenter = { 0.0f, 0.0f, 0.0f };
    float mTop = 0.0f;
    float mCut = 0.0f;
    float mLow = 0.0f;
    bool mHasLow = false;
    std::vector<SkeletalMesh3D*> mCasters;
};
static GlProjShadow sProjShadows[kMaxProjShadows];
static uint32_t sNumProjShadows = 0;

void GFX_RenderProjectedShadowMap(const std::vector<SkeletalMesh3D*>& casters)
{
    sNumProjShadows = 0;
    for (GlProjShadow& ps : sProjShadows)
        ps.mCasters.clear();

#if OCT_SKELETAL
    Camera3D* camera = ActiveCamera();
    if (casters.empty() || camera == nullptr)
        return;

    auto wornBy = [&casters](SkeletalMesh3D* caster) -> SkeletalMesh3D*
    {
        SkeletalMesh3D* top = nullptr;
        for (Node* n = caster->GetParent(); n != nullptr; n = n->GetParent())
        {
            for (SkeletalMesh3D* c : casters)
                top = (c == n) ? c : top;
        }
        return top;
    };
    auto boxOf = [](SkeletalMesh3D* caster, glm::vec3& p, float& radius, float& half)
    {
        p = caster->GetWorldPosition();
        Bounds b = caster->GetBounds();
        radius = (caster->GetBoundsRadiusOverride() > 0.0f) ? caster->GetBoundsRadiusOverride() : b.mRadius;
        half = glm::max(0.25f, radius * 0.5f);
    };

    uint32_t numGroups = 0;
    for (SkeletalMesh3D* caster : casters)
    {
        if (wornBy(caster) != nullptr)
            continue;                               // (with its wearer's group, below)
        glm::vec3 p;
        float radius, half;
        boxOf(caster, p, radius, half);
        GlProjShadow* group = nullptr;
        for (uint32_t g = 0; g < numGroups; ++g)
        {
            GlProjShadow& ps = sProjShadows[g];
            float room = ps.mHalf + 0.01f - half;
            if (room >= 0.0f && fabsf(p.x - ps.mCenter.x) <= room && fabsf(p.z - ps.mCenter.z) <= room)
            {
                group = &ps;
                break;
            }
        }

        if (group == nullptr)
        {
            if (numGroups == kMaxProjShadows)
                continue;

            group = &sProjShadows[numGroups++];
            group->mHalf = half;
            group->mCenter = p;
            group->mTop = p.y + radius;
            float low = 0.0f, high = 0.0f;
            group->mHasLow = caster->GetShadowRange(low, high);
            group->mCut = group->mHasLow ? high : p.y + kProjShadowAboveFeet;
            group->mLow = low;
        }

        group->mCasters.push_back(caster);
    }

    // the worn ones: into their wearer's group, its box grown round them (across; its height kept)
    for (SkeletalMesh3D* caster : casters)
    {
        SkeletalMesh3D* wearer = wornBy(caster);
        if (wearer == nullptr)
            continue;
        GlProjShadow* group = nullptr;
        for (uint32_t g = 0; g < numGroups && group == nullptr; ++g)
        {
            for (SkeletalMesh3D* c : sProjShadows[g].mCasters)
                group = (c == wearer) ? &sProjShadows[g] : group;
        }
        if (group == nullptr)
            continue;
        glm::vec3 p;
        float radius, half;
        boxOf(caster, p, radius, half);
        const float x0 = glm::min(group->mCenter.x - group->mHalf, p.x - half);
        const float x1 = glm::max(group->mCenter.x + group->mHalf, p.x + half);
        const float z0 = glm::min(group->mCenter.z - group->mHalf, p.z - half);
        const float z1 = glm::max(group->mCenter.z + group->mHalf, p.z + half);
        group->mCenter.x = 0.5f * (x0 + x1);
        group->mCenter.z = 0.5f * (z0 + z1);
        group->mHalf = 0.5f * glm::max(x1 - x0, z1 - z0);
        group->mTop = glm::max(group->mTop, p.y + radius);
        group->mCasters.push_back(caster);
    }

    if (numGroups == 0)
        return;

    // The casters in one grey: as dark as the world's shadow colour says (its colour, by its alpha).
    glm::vec4 sc = CurrentWorld()->GetShadowColor();
    glm::vec3 grey = glm::mix(glm::vec3(1.0f), glm::vec3(sc), glm::clamp(sc.a, 0.0f, 1.0f));
    glm::vec4 greyQ = glm::vec4(glm::vec3(float(uint8_t(grey.r * 255.0f)), float(uint8_t(grey.g * 255.0f)), float(uint8_t(grey.b * 255.0f))) / 255.0f, 1.0f);

    const GlProgram& prog = gGlContext.mFlat;
    GlUseProgram(prog);
    glUniform4fv(prog.mLoc[GU_COLOR], 1, &greyQ[0]);
    GlSetBlend(false);
    GlSetDepth(false, false);
    GlSetCull(0);
    GlSetColorMask(0xf);

    for (uint32_t g = 0; g < numGroups; ++g)
    {
        GlProjShadow& ps = sProjShadows[g];
        if (ps.mTex == 0)
        {
            glGenTextures(1, &ps.mTex);
            glBindTexture(GL_TEXTURE_2D, ps.mTex);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, kProjShadowRes, kProjShadowRes);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            // (outside the box: its white border, nothing smeared off an edge)
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

            glGenFramebuffers(1, &ps.mFbo);
            glBindFramebuffer(GL_FRAMEBUFFER, ps.mFbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, ps.mTex, 0);
        }

        // its camera over the middle of its box, looking straight down
        const glm::vec3 c = ps.mCenter;
        glm::mat4 view = glm::lookAt(c + glm::vec3(0.0f, 20.0f, 0.0f), c, glm::vec3(0.0f, 0.0f, -1.0f));
        glm::mat4 proj = glm::ortho(-ps.mHalf, ps.mHalf, -ps.mHalf, ps.mHalf, 0.1f, 200.0f);
        ps.mViewProj = proj * view;

        // white (no shadow), its border of two texels kept white
        glBindFramebuffer(GL_FRAMEBUFFER, ps.mFbo);
        glViewport(0, 0, kProjShadowRes, kProjShadowRes);
        glDisable(GL_SCISSOR_TEST);
        glClearColor(1.0f, 1.0f, 1.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glEnable(GL_SCISSOR_TEST);
        glScissor(2, 2, kProjShadowRes - 4, kProjShadowRes - 4);

        for (SkeletalMesh3D* caster : ps.mCasters)
        {
            SkeletalMesh* mesh = caster->GetSkeletalMesh();
            SkeletalMeshCompResource* res = caster->GetResource();
            if (mesh == nullptr || res->mVertexBuffer == 0 || res->mNumVertices < mesh->GetNumVertices() ||
                mesh->GetResource()->mNumIndices == 0)
                continue;

            glm::mat4 wvp = ps.mViewProj * caster->GetRenderTransform();
            glUniformMatrix4fv(prog.mLoc[GU_WVP], 1, GL_FALSE, &wvp[0][0]);
            GlBindVertices(GlLayout::Position, res->mVertexBuffer, 0);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mesh->GetResource()->mIndexBuffer);
            glDrawElements(GL_TRIANGLES, GLsizei(mesh->GetResource()->mNumIndices), GL_UNSIGNED_INT, nullptr);
        }
    }

    // Back to the frame.
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    GlApplyViewport();
    GlApplyScissor();
    sNumProjShadows = numGroups;
#endif
}

void GFX_DrawProjectedShadowReceivers(const std::vector<StaticMesh3D*>& receivers)
{
    if (sNumProjShadows == 0 || ActiveCamera() == nullptr)
        return;

    const GlProgram& prog = gGlContext.mReceiver;
    GlUseProgram(prog);

    // what's there times the shadow texture, only where the receiver is what's seen
    GlSetBlend(true, GL_DST_COLOR, GL_ZERO, GL_ZERO, GL_ONE);
    GlSetDepth(true, false, GL_LEQUAL);
    GlSetCull(GL_BACK);
    GlSetColorMask(0x7);
    glActiveTexture(GL_TEXTURE0);

    for (uint32_t g = 0; g < sNumProjShadows; ++g)
    {
        const GlProjShadow& ps = sProjShadows[g];
        const float reach = ps.mHalf * 1.42f;       // (the box's corner)
        bool bound = false;

        for (StaticMesh3D* comp : receivers)
        {
            StaticMesh* mesh = comp->GetStaticMesh();
            if (mesh == nullptr)
                continue;
            StaticMeshResource* res = mesh->GetResource();
            if (res->mVertexBuffer == 0 || res->mNumIndices == 0)
                continue;

            // only what lies under the box, not above the casters' top, nor wholly under the range's lowest
            Bounds b = comp->GetBounds();
            float dx = b.mCenter.x - ps.mCenter.x, dz = b.mCenter.z - ps.mCenter.z;
            float r = b.mRadius + reach;
            if (dx * dx + dz * dz > r * r || b.mCenter.y - b.mRadius > ps.mTop ||
                (ps.mHasLow && b.mCenter.y + b.mRadius < ps.mLow))
                continue;

            if (!bound)
            {
                glBindTexture(GL_TEXTURE_2D, ps.mTex);
                glUniformMatrix4fv(prog.mLoc[GU_SHADOW_VIEW_PROJ], 1, GL_FALSE, &ps.mViewProj[0][0]);
                glUniform4f(prog.mLoc[GU_CUT], ps.mCut, ps.mLow, ps.mHasLow ? 1.0f : 0.0f, 1.0f);
                bound = true;
            }

            // (the same matrix as its forward draw, made the same way: the same depth to the bit)
            GlSetTransformUniforms(prog, comp->GetRenderTransform());
            GlBindVertices(res->mHasColor ? GlLayout::VertexColor : GlLayout::Vertex, res->mVertexBuffer, 0);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, res->mIndexBuffer);
            glDrawElements(GL_TRIANGLES, GLsizei(res->mNumIndices), GL_UNSIGNED_INT, nullptr);
        }
    }

    // (the draws after this bind their own blending and depth)
    GlSetBlend(false);
    GlSetDepth(true, true, GL_LEQUAL);
}

// InstancedMeshComp
void GFX_DrawInstancedMeshComp(InstancedMesh3D* instancedMeshComp)
{
    // (not drawn: nor on the GameCube)
}

// TextMeshComp
void GFX_CreateTextMeshCompResource(TextMesh3D* textMeshComp)
{
}

void GFX_DestroyTextMeshCompResource(TextMesh3D* textMeshComp)
{
#if OCT_TEXT3D
    TextMeshCompResource* resource = textMeshComp->GetResource();
    if (resource->mVertexBuffer) glDeleteBuffers(1, &resource->mVertexBuffer);
    resource->mVertexBuffer = 0;
    resource->mNumVertices = 0;
    resource->mCapacity = 0;
#endif
}

void GFX_UpdateTextMeshCompVertexBuffer(TextMesh3D* textMeshComp, const std::vector<Vertex>& vertices)
{
#if OCT_TEXT3D
    TextMeshCompResource* resource = textMeshComp->GetResource();
    uint32_t numVertices = uint32_t(glm::max(textMeshComp->GetNumVisibleCharacters(), 0)) * 6;
    numVertices = glm::min(numVertices, uint32_t(vertices.size()));
    if (numVertices == 0)
    {
        resource->mNumVertices = 0;
        return;
    }

    if (resource->mVertexBuffer == 0)
        glGenBuffers(1, &resource->mVertexBuffer);

    glBindBuffer(GL_ARRAY_BUFFER, resource->mVertexBuffer);
    glBufferData(GL_ARRAY_BUFFER, numVertices * sizeof(Vertex), vertices.data(), GL_DYNAMIC_DRAW);
    resource->mNumVertices = numVertices;
    resource->mCapacity = numVertices;
#endif
}

void GFX_DrawTextMeshComp(TextMesh3D* textMeshComp)
{
#if OCT_TEXT3D
    TextMeshCompResource* resource = textMeshComp->GetResource();
    uint32_t numVertices = uint32_t(glm::max(textMeshComp->GetNumVisibleCharacters(), 0)) * 6;
    if (numVertices == 0 || resource->mVertexBuffer == 0 || CurrentWorld() == nullptr)
        return;
    numVertices = glm::min(numVertices, resource->mNumVertices);

    GlDrawSetup setup;
    setup.mMaterial = Material::AsLite(textMeshComp->GetMaterial());
    setup.mWorld = textMeshComp->GetRenderTransform();
    setup.mLightingChannels = textMeshComp->GetLightingChannels();
    GlBindForward(setup);

    GlBindVertices(GlLayout::Vertex, resource->mVertexBuffer, 0);
    glDrawArrays(GL_TRIANGLES, 0, GLsizei(numVertices));
#endif
}

// ParticleComp
void GFX_CreateParticleCompResource(Particle3D* particleComp)
{
}

void GFX_DestroyParticleCompResource(Particle3D* particleComp)
{
}

void GFX_UpdateParticleCompVertexBuffer(Particle3D* particleComp, const std::vector<VertexParticle>& vertices)
{
    // (streamed as it's drawn: GFX_DrawParticleComp)
}

void GFX_DrawParticleComp(Particle3D* particleComp)
{
#if OCT_PARTICLES
    uint32_t numParticles = particleComp->GetNumParticles();
    const std::vector<VertexParticle>& vertices = particleComp->GetVertices();
    if (numParticles == 0 || vertices.size() < numParticles * 4 || CurrentWorld() == nullptr)
        return;

    uintptr_t offset = GlStreamWrite(vertices.data(), uint32_t(numParticles * 4 * sizeof(VertexParticle)));

    // (their vertex colours on, no normals: as the GameCube's BindMaterial(material, true, false, false))
    GlDrawSetup setup;
    setup.mMaterial = Material::AsLite(particleComp->GetMaterial());
    setup.mWorld = particleComp->GetUseLocalSpace() ? particleComp->GetTransform() : glm::mat4(1.0f);
    setup.mLightingChannels = particleComp->GetLightingChannels();
    setup.mUseVertexColor = true;
    setup.mHasNormals = false;
    GlBindForward(setup);

    GlBindVertices(GlLayout::Particle, gGlContext.mStreamBuffer, offset);
    GlBindQuadIndices(numParticles);
    glDrawElements(GL_TRIANGLES, GLsizei(numParticles * 6), GL_UNSIGNED_INT, nullptr);
#endif
}

// Widgets: GX's two stages -- texture times vertex colour, times the widget's colour -- blended by alpha, no depth.
static void BindUi(const glm::mat3& transform, Texture* texture, glm::vec4 color)
{
    const GlProgram& prog = gGlContext.mUi;
    GlUseProgram(prog);

    glm::vec2 res = Renderer::Get()->GetScreenResolution();
    glUniformMatrix3fv(prog.mLoc[GU_TRANSFORM], 1, GL_FALSE, &transform[0][0]);
    glUniform2f(prog.mLoc[GU_RESOLUTION], glm::max(res.x, 1.0f), glm::max(res.y, 1.0f));
    color = glm::clamp(color, 0.0f, 1.0f);
    glUniform4fv(prog.mLoc[GU_COLOR], 1, &color[0]);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, GlTextureName(texture));

    GlSetBlend(true, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
    GlSetDepth(false, false);
    GlSetCull(0);
    GlSetColorMask(0x7);
}

// Quad
void GFX_CreateQuadResource(Quad* quad)
{
}

void GFX_DestroyQuadResource(Quad* quad)
{
}

void GFX_UpdateQuadResourceVertexData(Quad* quad)
{
}

void GFX_DrawQuad(Quad* quad)
{
    Texture* texture = quad->GetTexture() ? quad->GetTexture() : Renderer::Get()->mWhiteTexture.Get<Texture>();
    BindUi(quad->GetTransform(), texture, quad->GetColor());

    uintptr_t offset = GlStreamWrite(quad->GetVertices(), 4 * sizeof(VertexUI));
    GlBindVertices(GlLayout::UI, gGlContext.mStreamBuffer, offset);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

// Text
void GFX_CreateTextResource(Text* text)
{
}

void GFX_DestroyTextResource(Text* text)
{
}

void GFX_UpdateTextResourceVertexData(Text* text)
{
}

void GFX_DrawText(Text* text)
{
    uint32_t numVisibleChars = text->GetNumVisibleCharacters();
    if (numVisibleChars == 0 || text->GetVertices() == nullptr)
        return;

    // the font's glyphs scaled to the text's size, at its place (justified), then the widget's transform -- as
    // GX's guMtxScale, guMtxTransApply, ApplyWidgetRotation
    Rect rect = text->GetRect();
    Font* font = text->GetFont();
    glm::vec2 justOff = text->GetJustifiedOffset();
    int32_t fontSize = font ? font->GetSize() : 32;
    float scale = text->GetScaledTextSize() / float(fontSize);

    glm::mat3 m(1.0f);
    m[0][0] = scale;
    m[1][1] = scale;
    m[2][0] = rect.mX + justOff.x;
    m[2][1] = rect.mY + justOff.y;
    glm::mat3 transform = text->GetTransform() * m;

    Texture* texture = (font != nullptr && font->GetTexture() != nullptr) ? font->GetTexture() : Renderer::Get()->mWhiteTexture.Get<Texture>();
    BindUi(transform, texture, text->GetColor());

    uint32_t numVerts = numVisibleChars * TEXT_VERTS_PER_CHAR;
    uintptr_t offset = GlStreamWrite(text->GetVertices(), numVerts * sizeof(VertexUI));
    GlBindVertices(GlLayout::UI, gGlContext.mStreamBuffer, offset);
    glDrawArrays(GL_TRIANGLES, 0, GLsizei(numVerts));
}

// Poly
void GFX_CreatePolyResource(Poly* poly)
{
}

void GFX_DestroyPolyResource(Poly* poly)
{
}

void GFX_UpdatePolyResourceVertexData(Poly* poly)
{
}

void GFX_DrawPoly(Poly* poly)
{
#if OCT_UI_EXTRAS
    // A line strip through its vertices, at its place, as the Vulkan renderer draws it (the GameCube draws none).
    uint32_t numVerts = poly->GetNumVertices();
    if (numVerts == 0)
        return;

    Rect rect = poly->GetRect();
    glm::mat3 m(1.0f);
    m[2][0] = rect.mX;
    m[2][1] = rect.mY;
    glm::mat3 transform = poly->GetTransform() * m;

    Texture* texture = poly->GetTexture() ? poly->GetTexture() : Renderer::Get()->mWhiteTexture.Get<Texture>();
    BindUi(transform, texture, poly->GetColor());

    uintptr_t offset = GlStreamWrite(poly->GetVertices(), numVerts * sizeof(VertexUI));
    GlBindVertices(GlLayout::UI, gGlContext.mStreamBuffer, offset);
    glLineWidth(glm::max(poly->GetLineWidth(), 1.0f));
    glDrawArrays(GL_LINE_STRIP, 0, GLsizei(numVerts));
    glLineWidth(1.0f);
#endif
}

void GFX_DrawStaticMesh(StaticMesh* mesh, Material* material, const glm::mat4& transform, glm::vec4 color)
{
    // Debug draws: with their material while materials are on, else one flat colour (as lines in the wireframe and
    // collision views).
    if (mesh == nullptr || CurrentWorld() == nullptr)
        return;

    StaticMeshResource* res = mesh->GetResource();
    if (res->mVertexBuffer == 0 || res->mNumIndices == 0)
        return;

    if (gGlContext.mMaterialsEnabled)
    {
        GlDrawSetup setup;
        setup.mMaterial = Material::AsLite(material);
        setup.mWorld = transform;
        setup.mUseVertexColor = res->mHasColor;
        GlBindForward(setup);
        GlBindVertices(res->mHasColor ? GlLayout::VertexColor : GlLayout::Vertex, res->mVertexBuffer, 0);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, res->mIndexBuffer);
        glDrawElements(GL_TRIANGLES, GLsizei(res->mNumIndices), GL_UNSIGNED_INT, nullptr);
    }
    else
    {
        DrawFlatWire(res->mVertexBuffer, res->mHasColor, res->mIndexBuffer, res->mNumIndices, transform, color);
    }
}

void GFX_RenderPostProcessPasses()
{
}

#endif
