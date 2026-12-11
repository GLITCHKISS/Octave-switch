// The OpenGL backend's helpers: the GL state cache, vertex arrays and the stream buffer, the scene's lights, and the
// forward program set up for a material the way the GameCube's BindMaterial / SetupLightMask (GxUtils.cpp) set up
// GX -- the reference for how everything should look.
#if API_GL

#include "Graphics/GL/GlTypes.h"

#include "Engine.h"
#include "Renderer.h"
#include "World.h"
#include "Log.h"
#include "Assets/MaterialLite.h"
#include "Assets/Texture.h"
#include "Nodes/3D/Camera3d.h"

#include <string.h>

// ---- State ----

void GlInvalidateState()
{
    gGlContext.mState = GlStateCache();
}

void GlUseProgram(const GlProgram& program)
{
    if (gGlContext.mState.mProgram != program.mId)
    {
        glUseProgram(program.mId);
        gGlContext.mState.mProgram = program.mId;
    }
}

void GlSetBlend(bool enable, GLenum srcRgb, GLenum dstRgb, GLenum srcA, GLenum dstA, GLenum eq)
{
    GlStateCache& s = gGlContext.mState;
    if (s.mBlend != int32_t(enable))
    {
        if (enable) glEnable(GL_BLEND);
        else glDisable(GL_BLEND);
        s.mBlend = int32_t(enable);
    }

    if (enable && (s.mSrcRgb != srcRgb || s.mDstRgb != dstRgb || s.mSrcA != srcA || s.mDstA != dstA))
    {
        glBlendFuncSeparate(srcRgb, dstRgb, srcA, dstA);
        s.mSrcRgb = srcRgb;
        s.mDstRgb = dstRgb;
        s.mSrcA = srcA;
        s.mDstA = dstA;
    }

    if (enable && s.mEq != eq)
    {
        glBlendEquation(eq);
        s.mEq = eq;
    }
}

void GlSetDepth(bool test, bool write, GLenum func)
{
    GlStateCache& s = gGlContext.mState;

    // (as GX_SetZMode: with the test off nothing is written either -- GL would skip the writes anyway)
    if (s.mDepthTest != int32_t(test))
    {
        if (test) glEnable(GL_DEPTH_TEST);
        else glDisable(GL_DEPTH_TEST);
        s.mDepthTest = int32_t(test);
    }

    if (s.mDepthWrite != int32_t(write))
    {
        glDepthMask(write ? GL_TRUE : GL_FALSE);
        s.mDepthWrite = int32_t(write);
    }

    if (test && s.mDepthFunc != func)
    {
        glDepthFunc(func);
        s.mDepthFunc = func;
    }
}

void GlSetCull(GLenum mode)
{
    GlStateCache& s = gGlContext.mState;
    if (s.mCull != int32_t(mode))
    {
        if (mode == 0)
        {
            glDisable(GL_CULL_FACE);
        }
        else
        {
            if (s.mCull <= 0) glEnable(GL_CULL_FACE);
            glCullFace(mode);
        }
        s.mCull = int32_t(mode);
    }
}

void GlSetColorMask(uint32_t mask)
{
    GlStateCache& s = gGlContext.mState;
    if (s.mColorMask != int32_t(mask))
    {
        glColorMask((mask & 1) ? GL_TRUE : GL_FALSE, (mask & 2) ? GL_TRUE : GL_FALSE,
                    (mask & 4) ? GL_TRUE : GL_FALSE, (mask & 8) ? GL_TRUE : GL_FALSE);
        s.mColorMask = int32_t(mask);
    }
}

// The engine's rectangles are y down from the top of the window; GL's are y up from the bottom.
void GlApplyViewport()
{
    const int32_t* v = gGlContext.mViewport;
    glViewport(v[0], gGlContext.mFbHeight - (v[1] + v[3]), v[2], v[3]);
}

void GlApplyScissor()
{
    const int32_t* s = gGlContext.mScissor;
    int32_t w = (s[2] > 0) ? s[2] : 0;
    int32_t h = (s[3] > 0) ? s[3] : 0;
    glScissor(s[0], gGlContext.mFbHeight - (s[1] + h), w, h);
}

// ---- Vertices ----

static void EnableAttribs(uint32_t mask)
{
    GlStateCache& s = gGlContext.mState;
    if (s.mAttribsEnabled == mask)
        return;

    for (uint32_t i = 0; i < 5; ++i)
    {
        uint32_t bit = (1u << i);
        if ((mask & bit) != (s.mAttribsEnabled & bit) || s.mAttribsEnabled == 0xffffffff)
        {
            if (mask & bit) glEnableVertexAttribArray(i);
            else glDisableVertexAttribArray(i);
        }
    }
    s.mAttribsEnabled = mask;
}

void GlBindVertices(GlLayout layout, GLuint buffer, uintptr_t offset, GLuint colorBuffer)
{
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    const char* base = (const char*)offset;

    // What a draw's vertices don't carry reads the attribute's constant: a normal facing +Z (as the Vulkan particle
    // shader takes), white for the colour.
    switch (layout)
    {
    case GlLayout::Vertex:
    case GlLayout::VertexColor:
    {
        const GLsizei stride = (layout == GlLayout::VertexColor) ? sizeof(VertexColor) : sizeof(Vertex);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, base + offsetof(Vertex, mPosition));
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride, base + offsetof(Vertex, mTexcoord0));
        glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, base + offsetof(Vertex, mTexcoord1));
        glVertexAttribPointer(3, 3, GL_FLOAT, GL_FALSE, stride, base + offsetof(Vertex, mNormal));
        uint32_t mask = 0x0f;
        if (colorBuffer != 0)
        {
            // instance colours: one RGBA8 a vertex, from their own buffer (over the mesh's own)
            glBindBuffer(GL_ARRAY_BUFFER, colorBuffer);
            glVertexAttribPointer(4, 4, GL_UNSIGNED_BYTE, GL_TRUE, 4, nullptr);
            glBindBuffer(GL_ARRAY_BUFFER, buffer);
            mask |= 0x10;
        }
        else if (layout == GlLayout::VertexColor)
        {
            glVertexAttribPointer(4, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, base + offsetof(VertexColor, mColor));
            mask |= 0x10;
        }
        else
        {
            glVertexAttrib4f(4, 1.0f, 1.0f, 1.0f, 1.0f);
        }
        EnableAttribs(mask);
        break;
    }
    case GlLayout::Particle:
    {
        const GLsizei stride = sizeof(VertexParticle);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, base + offsetof(VertexParticle, mPosition));
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride, base + offsetof(VertexParticle, mTexcoord));
        glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, base + offsetof(VertexParticle, mTexcoord));
        glVertexAttribPointer(4, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, base + offsetof(VertexParticle, mColor));
        glVertexAttrib3f(3, 0.0f, 0.0f, 1.0f);
        EnableAttribs(0x17);
        break;
    }
    case GlLayout::UI:
    {
        const GLsizei stride = sizeof(VertexUI);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, stride, base + offsetof(VertexUI, mPosition));
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride, base + offsetof(VertexUI, mTexcoord));
        glVertexAttribPointer(4, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, base + offsetof(VertexUI, mColor));
        EnableAttribs(0x13);
        break;
    }
    case GlLayout::Line:
    {
        const GLsizei stride = sizeof(VertexLine);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, base + offsetof(VertexLine, mPosition));
        glVertexAttribPointer(4, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, base + offsetof(VertexLine, mColor));
        EnableAttribs(0x11);
        break;
    }
    case GlLayout::Position:
    case GlLayout::PositionColor:
    {
        const GLsizei stride = (layout == GlLayout::PositionColor) ? sizeof(VertexColor) : sizeof(Vertex);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, base + offsetof(Vertex, mPosition));
        EnableAttribs(0x01);
        break;
    }
    }
}

uintptr_t GlStreamWrite(const void* data, uint32_t size)
{
    GlContext& ctx = gGlContext;
    glBindBuffer(GL_ARRAY_BUFFER, ctx.mStreamBuffer);

    uint32_t aligned = (size + 255u) & ~255u;
    if (aligned > ctx.mStreamSize)
    {
        // Bigger than it all: room made for it (and twice that, for what comes after).
        ctx.mStreamSize = aligned * 2;
        ctx.mStreamOffset = 0;
        glBufferData(GL_ARRAY_BUFFER, ctx.mStreamSize, nullptr, GL_STREAM_DRAW);
    }
    else if (ctx.mStreamOffset + aligned > ctx.mStreamSize)
    {
        // Full: orphaned, the GPU keeps the old storage for what it has yet to draw from it.
        ctx.mStreamOffset = 0;
        glBufferData(GL_ARRAY_BUFFER, ctx.mStreamSize, nullptr, GL_STREAM_DRAW);
    }

    uintptr_t offset = ctx.mStreamOffset;
    glBufferSubData(GL_ARRAY_BUFFER, GLintptr(offset), size, data);
    ctx.mStreamOffset += aligned;
    return offset;
}

void GlBindQuadIndices(uint32_t numQuads)
{
    GlContext& ctx = gGlContext;
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ctx.mQuadIndexBuffer);

    if (numQuads > ctx.mQuadIndexQuads)
    {
        uint32_t quads = glm::max(numQuads, ctx.mQuadIndexQuads * 2);
        quads = glm::max(quads, 256u);
        std::vector<uint32_t> indices(quads * 6);
        for (uint32_t q = 0; q < quads; ++q)
        {
            // the two triangles as the GameCube's particles draw them: 0 1 2, then 2 1 3
            uint32_t v = q * 4;
            uint32_t* i = &indices[q * 6];
            i[0] = v + 0; i[1] = v + 1; i[2] = v + 2;
            i[3] = v + 2; i[4] = v + 1; i[5] = v + 3;
        }
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, indices.size() * sizeof(uint32_t), indices.data(), GL_STATIC_DRAW);
        ctx.mQuadIndexQuads = quads;
    }
}

// ---- Lights ----

// A colour as GX holds it in a register: clamped, each channel to 8 bits (truncated, as the casts in GxUtils.cpp).
static glm::vec3 Quantize(glm::vec3 c)
{
    c = glm::clamp(c, 0.0f, 1.0f);
    return glm::vec3(float(uint8_t(c.r * 255.0f)), float(uint8_t(c.g * 255.0f)), float(uint8_t(c.b * 255.0f))) / 255.0f;
}

static float QuantizeA(float a)
{
    return float(uint8_t(glm::clamp(a, 0.0f, 1.0f) * 255.0f)) / 255.0f;
}

void GlSetupLights()
{
    GlContext& ctx = gGlContext;
    ctx.mNumSceneLights = 0;

    if (ctx.mWorld == nullptr)
        return;

    const std::vector<LightData>& lights = Renderer::Get()->GetLightData();
    for (uint32_t i = 0; i < lights.size() && ctx.mNumSceneLights < MAX_LIGHTS_PER_DRAW; ++i)
    {
        const LightData& ld = lights[i];

        // A light that comes out black (its intensity 0) adds nothing: left out, as the GameCube leaves it out.
        glm::vec3 color = Quantize(glm::vec3(ld.mColor) * ctx.mInvColorScale * ld.mIntensity);
        if (color == glm::vec3(0.0f))
            continue;

        GlSceneLight& light = ctx.mSceneLights[ctx.mNumSceneLights++];
        light.mData = ld;
        light.mColor = color;

        if (ld.mType == LightType::Directional)
        {
            glm::vec3 dir = ld.mDirection;
            dir = (glm::dot(dir, dir) > 0.0f) ? glm::normalize(dir) : glm::vec3(0.0f, -1.0f, 0.0f);
            light.mPos = glm::vec4(dir, 0.0f);
            light.mAtten = glm::vec2(0.0f);
        }
        else
        {
            light.mPos = glm::vec4(ld.mPosition, 1.0f);

            // GX_InitLightDistAttn(radius, 0.25, GX_DA_MEDIUM): k1 = 0.5 (1 - 0.25) / (0.25 r), k2 = that / r -- a
            // quarter as bright at the radius, never quite nothing past it. (No radius: GX_DA_OFF.)
            float r = ld.mRadius;
            light.mAtten = (r > 0.0f) ? glm::vec2(1.5f / r, 1.5f / (r * r)) : glm::vec2(0.0f);
        }
    }
}

// ---- The forward program for a material ----

GLuint GlTextureName(Texture* texture)
{
    if (texture == nullptr || texture->GetResource()->mTexture == 0)
    {
        Texture* white = Renderer::Get()->mWhiteTexture.Get<Texture>();
        return white ? white->GetResource()->mTexture : 0;
    }
    return texture->GetResource()->mTexture;
}

void GlSetTransformUniforms(const GlProgram& program, const glm::mat4& world)
{
    Camera3D* camera = gGlContext.mWorld ? gGlContext.mWorld->GetActiveCamera() : nullptr;
    glm::mat4 viewProj = camera ? camera->GetViewProjectionMatrix() : glm::mat4(1.0f);
    glm::mat4 view = camera ? camera->GetViewMatrix() : glm::mat4(1.0f);

    glm::mat4 wvp = viewProj * world;
    glUniformMatrix4fv(program.mLoc[GU_WVP], 1, GL_FALSE, &wvp[0][0]);

    if (program.mLoc[GU_WORLD] >= 0)
        glUniformMatrix4fv(program.mLoc[GU_WORLD], 1, GL_FALSE, &world[0][0]);

    if (program.mLoc[GU_NORMAL_MTX] >= 0)
    {
        glm::mat3 normalMtx = glm::transpose(glm::inverse(glm::mat3(world)));
        glUniformMatrix3fv(program.mLoc[GU_NORMAL_MTX], 1, GL_FALSE, &normalMtx[0][0]);
    }

    if (program.mLoc[GU_VIEW] >= 0)
        glUniformMatrix4fv(program.mLoc[GU_VIEW], 1, GL_FALSE, &view[0][0]);
}

void GlBindForward(const GlDrawSetup& setup)
{
    GlContext& ctx = gGlContext;
    const GlProgram& prog = ctx.mForward;
    GlUseProgram(prog);

    MaterialLite* material = setup.mMaterial ? setup.mMaterial : Renderer::Get()->GetDefaultMaterial();
    const bool useVertexColor = setup.mUseVertexColor;
    const bool baked = setup.mBaked;

    const ShadingModel shadingModel = material->GetShadingModel();
    const BlendMode blendMode = material->GetBlendMode();
    const VertexColorMode vertexColorMode = material->GetVertexColorMode();
    const glm::vec4 color = material->GetColor();
    const float opacity = material->GetOpacity();
    const bool unlit = (shadingModel == ShadingModel::Unlit);
    // (Toon draws as Lit, as on the GameCube: GX has no stepped lighting, and the game's look is tuned there.)

    GlSetTransformUniforms(prog, setup.mWorld);

    // UV offset and scale for each UV set
    glm::vec4 uvOffsetScale[2];
    for (uint32_t i = 0; i < 2; ++i)
    {
        glm::vec2 o = material->GetUvOffset(int32_t(i));
        glm::vec2 s = material->GetUvScale(int32_t(i));
        uvOffsetScale[i] = glm::vec4(o.x, o.y, s.x, s.y);
    }
    glUniform4fv(prog.mLoc[GU_UV_OFFSET_SCALE], 2, &uvOffsetScale[0][0]);
    glUniform1i(prog.mLoc[GU_HAS_NORMALS], setup.mHasNormals ? 1 : 0);

    // The texture slots, as BindMaterial walks them: slot 0 always (white when it has no texture), the others where
    // their TEV mode draws and they have a texture; a warp slot is no stage of its own.
    int32_t warpSlot = material->GetWarpSlot();
    Texture* warpTexture = (warpSlot >= 0) ? material->GetTexture(uint32_t(warpSlot)) : nullptr;

    GLint slotMode[4] = { -1, -1, -1, -1 };
    GLint slotUv[4] = { 0, 0, 0, 0 };
    uint32_t numStages = 0;
    for (uint32_t i = 0; i < MATERIAL_LITE_MAX_TEXTURES; ++i)
    {
        Texture* texture = material->GetTexture(i);
        TevMode tevMode = (i == 0) ? TevMode::Replace : material->GetTevMode(i);
        uint32_t uvMap = material->GetUvMap(i);
        slotUv[i] = GLint(uvMap);

        if (i == 0 && texture == nullptr)
            texture = Renderer::Get()->mWhiteTexture.Get<Texture>();

        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, GlTextureName(texture));

        if (tevMode != TevMode::Pass && tevMode != TevMode::Warp && tevMode != TevMode::Count && texture != nullptr)
        {
            slotMode[i] = GLint(tevMode);
            numStages++;
        }
    }
    glUniform4iv(prog.mLoc[GU_SLOT_MODE], 1, slotMode);
    glUniform4iv(prog.mLoc[GU_SLOT_UV], 1, slotUv);

    const bool warp = (warpTexture != nullptr && numStages > 0);
    glUniform1i(prog.mLoc[GU_WARP_SLOT], warp ? warpSlot : 0);
    glUniform1f(prog.mLoc[GU_WARP_STRENGTH], material->GetWarpStrength());

    const bool refract = material->IsRefract() && ctx.mSceneValid;
    glUniform1i(prog.mLoc[GU_REFRACT], refract ? 1 : 0);
    if (refract)
    {
        glActiveTexture(GL_TEXTURE4);
        glBindTexture(GL_TEXTURE_2D, ctx.mSceneTex);
        glUniform2f(prog.mLoc[GU_INV_FB_SIZE], 1.0f / float(ctx.mFbWidth), 1.0f / float(ctx.mFbHeight));
    }
    glActiveTexture(GL_TEXTURE0);

    // The colour channel: the material colour (alpha over 1 doubles it: half in the channel, the stage scales it by
    // 2), its alpha times the opacity; lit by the ambient and the draw's lights.
    const float colorScale = ctx.mColorScale;
    const bool applyColorScale = (colorScale != 1.0f) && !(unlit && !useVertexColor);
    const bool doubleColorScale = applyColorScale && !unlit && useVertexColor && !baked;
    const bool alphaX2 = (color.a > 1.0f);
    glm::vec4 matColor = color;
    if (alphaX2)
        matColor.a *= 0.5f;
    matColor = glm::clamp(matColor, 0.0f, 1.0f);
    const float opacityScale = !(useVertexColor || unlit) ? ctx.mInvColorScale : 1.0f;
    glm::vec4 matColorQ = glm::vec4(Quantize(glm::vec3(matColor)), QuantizeA(matColor.a * opacity * opacityScale));
    glUniform4fv(prog.mLoc[GU_MAT_COLOR], 1, &matColorQ[0]);
    glUniform1i(prog.mLoc[GU_LIT], unlit ? 0 : 1);

    glm::vec3 ambient = baked ? glm::vec3(0.0f) : Quantize(glm::vec3(ctx.mWorld->GetAmbientLightColor()) * ctx.mInvColorScale);
    glUniform3fv(prog.mLoc[GU_AMBIENT], 1, &ambient[0]);

    // The draw's lights (SetupLightMask): those on one of its lighting channels, and not the All-domain lights over
    // baked light.
    glm::vec4 lightPos[MAX_LIGHTS_PER_DRAW];
    glm::vec3 lightColor[MAX_LIGHTS_PER_DRAW];
    glm::vec2 lightAtten[MAX_LIGHTS_PER_DRAW];
    bool lightUsed[MAX_LIGHTS_PER_DRAW] = {};
    int32_t numLights = 0;
    if (!unlit)
    {
        for (uint32_t i = 0; i < ctx.mNumSceneLights; ++i)
        {
            const GlSceneLight& light = ctx.mSceneLights[i];
            if (light.mData.mDomain == LightingDomain::All && baked)
                continue;
            if ((light.mData.mLightingChannels & setup.mLightingChannels) == 0)
                continue;

            lightPos[numLights] = light.mPos;
            lightColor[numLights] = light.mColor;
            lightAtten[numLights] = light.mAtten;
            lightUsed[i] = true;
            numLights++;
        }
    }
    glUniform1i(prog.mLoc[GU_NUM_LIGHTS], numLights);
    if (numLights > 0)
    {
        glUniform4fv(prog.mLoc[GU_LIGHT_POS], numLights, &lightPos[0][0]);
        glUniform3fv(prog.mLoc[GU_LIGHT_COLOR], numLights, &lightColor[0][0]);
        glUniform2fv(prog.mLoc[GU_LIGHT_ATTEN], numLights, &lightAtten[0][0]);
    }

    glUniform1i(prog.mLoc[GU_VERTEX_COLOR_MODE], int32_t(vertexColorMode));
    glUniform1i(prog.mLoc[GU_USE_VERTEX_COLOR], useVertexColor ? 1 : 0);
    glUniform1i(prog.mLoc[GU_BAKED], baked ? 1 : 0);
    glUniform1i(prog.mLoc[GU_UNLIT_BAKED], (unlit && baked) ? 1 : 0);
    glUniform1f(prog.mLoc[GU_MAT_SCALE], doubleColorScale ? colorScale : 1.0f);
    glUniform1f(prog.mLoc[GU_ALPHA_SCALE], alphaX2 ? 2.0f : (doubleColorScale ? colorScale : 1.0f));
    glUniform1f(prog.mLoc[GU_COLOR_SCALE], applyColorScale ? colorScale : 1.0f);

    // Specular: the sharp kind for up to two directional lights of the draw's; the GX kind for the scene's first
    // directional light, and not with vertex colours. Both per pixel here.
    int32_t specCount = 0;
    glm::vec3 specDir[2];
    glm::vec3 specColor[2];
    const float specular = material->GetSpecular();
    if (specular > 0.0f && !unlit && setup.mHasNormals)
    {
        if (material->IsSharpSpecular())
        {
            glm::vec3 k = glm::vec3(color) * specular;
            for (uint32_t i = 0; i < ctx.mNumSceneLights && specCount < 2; ++i)
            {
                if (!lightUsed[i] || ctx.mSceneLights[i].mData.mType != LightType::Directional)
                    continue;
                specDir[specCount] = glm::vec3(ctx.mSceneLights[i].mPos);
                specColor[specCount] = Quantize(k * ctx.mSceneLights[i].mColor);
                specCount++;
            }
        }
        else if (!useVertexColor)
        {
            for (uint32_t i = 0; i < ctx.mNumSceneLights; ++i)
            {
                if (ctx.mSceneLights[i].mData.mType != LightType::Directional)
                    continue;
                specDir[0] = glm::vec3(ctx.mSceneLights[i].mPos);
                specColor[0] = Quantize(glm::vec3(color) * specular * ctx.mInvColorScale) * ctx.mSceneLights[i].mColor;
                specCount = 1;
                break;
            }
        }
    }
    glUniform1i(prog.mLoc[GU_SPEC_COUNT], specCount);
    if (specCount > 0)
    {
        Camera3D* camera = ctx.mWorld->GetActiveCamera();
        glm::vec3 camPos = camera ? camera->GetWorldPosition() : glm::vec3(0.0f);
        glUniform3fv(prog.mLoc[GU_SPEC_DIR], specCount, &specDir[0][0]);
        glUniform3fv(prog.mLoc[GU_SPEC_COLOR], specCount, &specColor[0][0]);
        glUniform1f(prog.mLoc[GU_SHININESS], glm::max(material->GetShininess(), 1.0f));
        glUniform3fv(prog.mLoc[GU_CAMERA_POS], 1, &camPos[0]);
    }

    // Blending and depth (BindMaterial's blend modes); the alpha compare in the shader
    const bool depthTest = !material->IsDepthTestDisabled();
    int32_t alphaTest = 0;
    glm::vec2 alphaRef(0.0f);

    switch (blendMode)
    {
    case BlendMode::Masked:
        GlSetBlend(false);
        GlSetDepth(depthTest, depthTest);
        alphaTest = 1;
        alphaRef.x = float(int32_t(material->GetMaskCutoff() * 255.0f));
        break;
    case BlendMode::Translucent:
        GlSetBlend(true, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
        GlSetDepth(depthTest, false);
        break;
    case BlendMode::Additive:
        GlSetBlend(true, GL_SRC_ALPHA, GL_ONE, GL_ZERO, GL_ONE);
        GlSetDepth(depthTest, false);
        break;
    case BlendMode::Subtractive:
        // what's behind less the colour (GX_BM_SUBTRACT)
        GlSetBlend(true, GL_ONE, GL_ONE, GL_ZERO, GL_ONE, GL_FUNC_REVERSE_SUBTRACT);
        GlSetDepth(depthTest, false);
        break;
    case BlendMode::Opaque:
    default:
        GlSetBlend(false);
        GlSetDepth(depthTest, depthTest);
        break;
    }

    // the alpha band: kept only at most the one value or at least the other; the other way round, only what's
    // between -- and, additive, its colour added flat (ONE, ONE)
    if (material->HasAlphaBand())
    {
        const float below = float(uint8_t(glm::clamp(material->GetAlphaKeepBelow(), 0.0f, 1.0f) * 255.0f));
        const float above = float(uint8_t(glm::clamp(material->GetAlphaKeepAbove(), 0.0f, 1.0f) * 255.0f));
        alphaRef = glm::vec2(below, above);
        if (below > above)
        {
            alphaTest = 3;
            if (blendMode == BlendMode::Additive)
                GlSetBlend(true, GL_ONE, GL_ONE, GL_ZERO, GL_ONE);
        }
        else
        {
            alphaTest = 2;
        }
    }
    glUniform1i(prog.mLoc[GU_ALPHA_TEST], alphaTest);
    glUniform2fv(prog.mLoc[GU_ALPHA_REF], 1, &alphaRef[0]);

    // (the framebuffer's alpha left alone, as GX_SetAlphaUpdate(GX_FALSE): the shadow volumes keep their marks in it)
    GlSetColorMask(0x7);

    // Fog, for the material's Apply Fog
    const int32_t fogMode = material->ShouldApplyFog() ? ctx.mFogMode : 0;
    glUniform1i(prog.mLoc[GU_FOG_MODE], fogMode);
    if (fogMode != 0)
    {
        glUniform2f(prog.mLoc[GU_FOG_RANGE], ctx.mFogStart, ctx.mFogEnd);
        glUniform3fv(prog.mLoc[GU_FOG_COLOR], 1, &ctx.mFogColor[0]);
    }

    switch (material->GetCullMode())
    {
    case CullMode::None: GlSetCull(0); break;
    case CullMode::Front: GlSetCull(GL_FRONT); break;
    case CullMode::Back:
    default: GlSetCull(GL_BACK); break;
    }
}

// ---- Errors ----

void GlCheckErrors(const char* where)
{
    GLenum err;
    while ((err = glGetError()) != GL_NO_ERROR)
    {
        if (gGlContext.mErrorsLogged < 64)
        {
            LogError("GL error 0x%04x (%s)", uint32_t(err), where);
            gGlContext.mErrorsLogged++;
        }
    }
}

static void APIENTRY GlDebugCallback(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length, const GLchar* message, const void* user)
{
    // (notifications are mesa telling what it did, not what's wrong)
    if (severity == GL_DEBUG_SEVERITY_NOTIFICATION)
        return;

    if (gGlContext.mErrorsLogged < 64)
    {
        gGlContext.mErrorsLogged++;
        if (type == GL_DEBUG_TYPE_ERROR)
            LogError("GL: %s", message);
        else
            LogWarning("GL: %s", message);
    }
}

void GlInstallDebugOutput()
{
    glEnable(GL_DEBUG_OUTPUT);
    glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
    glDebugMessageCallback(GlDebugCallback, nullptr);
}

#endif
