#pragma once

#include <GL/gl.h>

/* The functions that programs for OpenGL nearly always need as well. */

void gluPerspective(GLdouble angle, GLdouble aspect, GLdouble near, GLdouble far);
void gluLookAt(GLdouble eye_x, GLdouble eye_y, GLdouble eye_z,
               GLdouble centre_x, GLdouble centre_y, GLdouble centre_z,
               GLdouble up_x, GLdouble up_y, GLdouble up_z);
void gluOrtho2D(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top);

/* Load a texture of any size, along with smaller versions of it. It gets the next power of two if
 * it is something else. Returns 0, or an error. */
GLint gluBuild2DMipmaps(GLenum target, GLint components, GLsizei width, GLsizei height,
                        GLenum format, GLenum type, const void *pixels);

const GLubyte *gluErrorString(GLenum error);
