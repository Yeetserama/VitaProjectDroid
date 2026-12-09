/*
 * Copyright (C) 2026 The AndroidOnVita project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/*
 * GLES1.1 entry points missing from LinuxOnVita's vita_gl1.c.
 *
 * SurfaceFlinger 4.2.2 links against libGLESv1_CM and uses the fixed-point
 * GLES1 API (glTexParameterx, glColor4x, glGetFixedv, ...) plus the OES
 * framebuffer extensions.  vita_gl1.c implements the floating-point GL 1.x
 * surface; the wrappers here forward to those implementations, or to the
 * GLES2 core in libGLESv2_vita.so for the OES aliases.
 */

#include <GLES/gl.h>

#include "vita_gl_internal.h"

/*
 * Desktop-GL entry points implemented by vita_gl1.c but absent from the
 * GLES1 header (GLES1 only specifies the float/fixed variants).
 */
extern void glClearDepth(GLclampf depth);
extern void glDepthRange(GLclampf zNear, GLclampf zFar);
extern void glMultiTexCoord2f(GLenum target, GLfloat s, GLfloat t);

#define VITA_FIX(x) ((GLfloat)(x) * (1.0f / 65536.0f))

/* GLES2 core entry points used by the OES framebuffer aliases. */
extern void glGenFramebuffers(GLsizei n, GLuint* framebuffers);
extern void glDeleteFramebuffers(GLsizei n, const GLuint* framebuffers);
extern void glBindFramebuffer(GLenum target, GLuint framebuffer);
extern GLenum glCheckFramebufferStatus(GLenum target);
extern void glFramebufferTexture2D(GLenum target, GLenum attachment,
                                   GLenum textarget, GLuint texture,
                                   GLint level);
extern void glFramebufferRenderbuffer(GLenum target, GLenum attachment,
                                      GLenum renderbuffertarget,
                                      GLuint renderbuffer);
extern GLboolean glIsFramebuffer(GLuint framebuffer);
extern void glGenRenderbuffers(GLsizei n, GLuint* renderbuffers);
extern void glDeleteRenderbuffers(GLsizei n, const GLuint* renderbuffers);
extern void glBindRenderbuffer(GLenum target, GLuint renderbuffer);
extern void glRenderbufferStorage(GLenum target, GLenum internalformat,
                                  GLsizei width, GLsizei height);
extern GLboolean glIsRenderbuffer(GLuint renderbuffer);

VITA_GL_EXPORT void glAlphaFuncx(GLenum func, GLclampx ref)
{
    glAlphaFunc(func, VITA_FIX(ref));
}

VITA_GL_EXPORT void glClearColorx(GLclampx red, GLclampx green,
                                  GLclampx blue, GLclampx alpha)
{
    glClearColor(VITA_FIX(red), VITA_FIX(green), VITA_FIX(blue),
                 VITA_FIX(alpha));
}

VITA_GL_EXPORT void glClearDepthx(GLclampx depth)
{
    glClearDepth(VITA_FIX(depth));
}

VITA_GL_EXPORT void glClipPlanex(GLenum plane, const GLfixed* equation)
{
    GLfloat eq[4];

    if (equation == NULL)
        return;
    eq[0] = VITA_FIX(equation[0]);
    eq[1] = VITA_FIX(equation[1]);
    eq[2] = VITA_FIX(equation[2]);
    eq[3] = VITA_FIX(equation[3]);
    glClipPlanef(plane, eq);
}

VITA_GL_EXPORT void glColor4x(GLfixed red, GLfixed green, GLfixed blue,
                              GLfixed alpha)
{
    glColor4f(VITA_FIX(red), VITA_FIX(green), VITA_FIX(blue),
              VITA_FIX(alpha));
}

VITA_GL_EXPORT void glDepthRangex(GLclampx zNear, GLclampx zFar)
{
    glDepthRange(VITA_FIX(zNear), VITA_FIX(zFar));
}

VITA_GL_EXPORT void glFogx(GLenum pname, GLfixed param)
{
    glFogf(pname, VITA_FIX(param));
}

VITA_GL_EXPORT void glFogxv(GLenum pname, const GLfixed* params)
{
    GLfloat v[4];

    if (params == NULL)
        return;
    v[0] = VITA_FIX(params[0]);
    v[1] = VITA_FIX(params[1]);
    v[2] = VITA_FIX(params[2]);
    v[3] = VITA_FIX(params[3]);
    glFogfv(pname, v);
}

VITA_GL_EXPORT void glFrustumx(GLfixed left, GLfixed right, GLfixed bottom,
                               GLfixed top, GLfixed zNear, GLfixed zFar)
{
    glFrustumf(VITA_FIX(left), VITA_FIX(right), VITA_FIX(bottom),
               VITA_FIX(top), VITA_FIX(zNear), VITA_FIX(zFar));
}

VITA_GL_EXPORT void glGetFixedv(GLenum pname, GLfixed* params)
{
    GLfloat values[16];
    int count = 1;
    int i;

    if (params == NULL)
        return;
    switch (pname) {
    case GL_CURRENT_NORMAL:
        count = 3;
        break;
    case GL_VIEWPORT:
    case GL_SCISSOR_BOX:
    case GL_COLOR_CLEAR_VALUE:
    case GL_COLOR_WRITEMASK:
    case GL_CURRENT_COLOR:
    case GL_CURRENT_TEXTURE_COORDS:
    case GL_FOG_COLOR:
    case GL_LIGHT_MODEL_AMBIENT:
    case GL_TEXTURE_ENV_COLOR:
        count = 4;
        break;
    case GL_MODELVIEW_MATRIX:
    case GL_PROJECTION_MATRIX:
    case GL_TEXTURE_MATRIX:
        count = 16;
        break;
    default:
        count = 1;
        break;
    }
    glGetFloatv(pname, values);
    for (i = 0; i < count; i++)
        params[i] = (GLfixed)(values[i] * 65536.0f);
}

VITA_GL_EXPORT void glLightx(GLenum light, GLenum pname, GLfixed param)
{
    glLightf(light, pname, VITA_FIX(param));
}

VITA_GL_EXPORT void glLightxv(GLenum light, GLenum pname,
                              const GLfixed* params)
{
    GLfloat v[4];

    if (params == NULL)
        return;
    v[0] = VITA_FIX(params[0]);
    v[1] = VITA_FIX(params[1]);
    v[2] = VITA_FIX(params[2]);
    v[3] = VITA_FIX(params[3]);
    glLightfv(light, pname, v);
}

VITA_GL_EXPORT void glLightModelx(GLenum pname, GLfixed param)
{
    glLightModelf(pname, VITA_FIX(param));
}

VITA_GL_EXPORT void glLightModelxv(GLenum pname, const GLfixed* params)
{
    GLfloat v[4];

    if (params == NULL)
        return;
    v[0] = VITA_FIX(params[0]);
    v[1] = VITA_FIX(params[1]);
    v[2] = VITA_FIX(params[2]);
    v[3] = VITA_FIX(params[3]);
    glLightModelfv(pname, v);
}

VITA_GL_EXPORT void glLineWidthx(GLfixed width)
{
    glLineWidth(VITA_FIX(width));
}

VITA_GL_EXPORT void glLoadMatrixx(const GLfixed* m)
{
    GLfloat v[16];
    int i;

    if (m == NULL)
        return;
    for (i = 0; i < 16; i++)
        v[i] = VITA_FIX(m[i]);
    glLoadMatrixf(v);
}

VITA_GL_EXPORT void glMaterialx(GLenum face, GLenum pname, GLfixed param)
{
    glMaterialf(face, pname, VITA_FIX(param));
}

VITA_GL_EXPORT void glMaterialxv(GLenum face, GLenum pname,
                                 const GLfixed* params)
{
    GLfloat v[4];

    if (params == NULL)
        return;
    v[0] = VITA_FIX(params[0]);
    v[1] = VITA_FIX(params[1]);
    v[2] = VITA_FIX(params[2]);
    v[3] = VITA_FIX(params[3]);
    glMaterialfv(face, pname, v);
}

VITA_GL_EXPORT void glMultMatrixx(const GLfixed* m)
{
    GLfloat v[16];
    int i;

    if (m == NULL)
        return;
    for (i = 0; i < 16; i++)
        v[i] = VITA_FIX(m[i]);
    glMultMatrixf(v);
}

VITA_GL_EXPORT void glMultiTexCoord4x(GLenum target, GLfixed s, GLfixed t,
                                      GLfixed r, GLfixed q)
{
    /*
     * vita_gl1.c models two 2D texture coordinate sets; the third and fourth
     * components are not used by its fixed-function pipeline.
     */
    (void)r;
    (void)q;
    glMultiTexCoord2f(target, VITA_FIX(s), VITA_FIX(t));
}

VITA_GL_EXPORT void glNormal3x(GLfixed nx, GLfixed ny, GLfixed nz)
{
    glNormal3f(VITA_FIX(nx), VITA_FIX(ny), VITA_FIX(nz));
}

VITA_GL_EXPORT void glOrthox(GLfixed left, GLfixed right, GLfixed bottom,
                             GLfixed top, GLfixed zNear, GLfixed zFar)
{
    glOrthof(VITA_FIX(left), VITA_FIX(right), VITA_FIX(bottom), VITA_FIX(top),
             VITA_FIX(zNear), VITA_FIX(zFar));
}

VITA_GL_EXPORT void glPointSizex(GLfixed size)
{
    glPointSize(VITA_FIX(size));
}

VITA_GL_EXPORT void glPolygonOffsetx(GLfixed factor, GLfixed units)
{
    glPolygonOffset(VITA_FIX(factor), VITA_FIX(units));
}

VITA_GL_EXPORT void glRotatex(GLfixed angle, GLfixed x, GLfixed y, GLfixed z)
{
    glRotatef(VITA_FIX(angle), VITA_FIX(x), VITA_FIX(y), VITA_FIX(z));
}

VITA_GL_EXPORT void glSampleCoveragex(GLclampx value, GLboolean invert)
{
    glSampleCoverage(VITA_FIX(value), invert);
}

VITA_GL_EXPORT void glScalex(GLfixed x, GLfixed y, GLfixed z)
{
    glScalef(VITA_FIX(x), VITA_FIX(y), VITA_FIX(z));
}

VITA_GL_EXPORT void glTexEnvx(GLenum target, GLenum pname, GLfixed param)
{
    glTexEnvi(target, pname, (GLint)param);
}

VITA_GL_EXPORT void glTexEnvxv(GLenum target, GLenum pname,
                               const GLfixed* params)
{
    GLint v[4];

    if (params == NULL)
        return;
    v[0] = (GLint)params[0];
    v[1] = (GLint)params[1];
    v[2] = (GLint)params[2];
    v[3] = (GLint)params[3];
    glTexEnviv(target, pname, v);
}

VITA_GL_EXPORT void glTexParameterx(GLenum target, GLenum pname, GLfixed param)
{
    glTexParameteri(target, pname, (GLint)param);
}

VITA_GL_EXPORT void glTexParameterxv(GLenum target, GLenum pname,
                                     const GLfixed* params)
{
    GLint v[4];

    if (params == NULL)
        return;
    v[0] = (GLint)params[0];
    v[1] = (GLint)params[1];
    v[2] = (GLint)params[2];
    v[3] = (GLint)params[3];
    glTexParameteriv(target, pname, v);
}

VITA_GL_EXPORT void glTranslatex(GLfixed x, GLfixed y, GLfixed z)
{
    glTranslatef(VITA_FIX(x), VITA_FIX(y), VITA_FIX(z));
}

/* OES framebuffer aliases used by SurfaceFlinger. */
VITA_GL_EXPORT void glGenFramebuffersOES(GLsizei n, GLuint* framebuffers)
{
    glGenFramebuffers(n, framebuffers);
}

VITA_GL_EXPORT void glDeleteFramebuffersOES(GLsizei n,
                                            const GLuint* framebuffers)
{
    glDeleteFramebuffers(n, framebuffers);
}

VITA_GL_EXPORT void glBindFramebufferOES(GLenum target, GLuint framebuffer)
{
    glBindFramebuffer(target, framebuffer);
}

VITA_GL_EXPORT GLenum glCheckFramebufferStatusOES(GLenum target)
{
    return glCheckFramebufferStatus(target);
}

VITA_GL_EXPORT void glFramebufferTexture2DOES(GLenum target,
                                              GLenum attachment,
                                              GLenum textarget, GLuint texture,
                                              GLint level)
{
    glFramebufferTexture2D(target, attachment, textarget, texture, level);
}

VITA_GL_EXPORT void glFramebufferRenderbufferOES(GLenum target,
                                                 GLenum attachment,
                                                 GLenum renderbuffertarget,
                                                 GLuint renderbuffer)
{
    glFramebufferRenderbuffer(target, attachment, renderbuffertarget,
                              renderbuffer);
}

VITA_GL_EXPORT GLboolean glIsFramebufferOES(GLuint framebuffer)
{
    return glIsFramebuffer(framebuffer);
}

VITA_GL_EXPORT void glGenRenderbuffersOES(GLsizei n, GLuint* renderbuffers)
{
    glGenRenderbuffers(n, renderbuffers);
}

VITA_GL_EXPORT void glDeleteRenderbuffersOES(GLsizei n,
                                             const GLuint* renderbuffers)
{
    glDeleteRenderbuffers(n, renderbuffers);
}

VITA_GL_EXPORT void glBindRenderbufferOES(GLenum target, GLuint renderbuffer)
{
    glBindRenderbuffer(target, renderbuffer);
}

VITA_GL_EXPORT void glRenderbufferStorageOES(GLenum target,
                                             GLenum internalformat,
                                             GLsizei width, GLsizei height)
{
    glRenderbufferStorage(target, internalformat, width, height);
}

VITA_GL_EXPORT GLboolean glIsRenderbufferOES(GLuint renderbuffer)
{
    return glIsRenderbuffer(renderbuffer);
}
