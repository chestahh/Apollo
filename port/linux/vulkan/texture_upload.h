/*
TEXTURE_UPLOAD.H

Keep the existing texture owners and CPU conversions. Translate only
their upload operations, without loading any GL function pointers.
*/

#include "vulkan_game.h"

static GLuint upload_id;
static unsigned upload_levels;

static inline void texture_names_new(GLsizei count, GLuint *names)
{
	while (count-- > 0) *names++ = vulkan_texture();
}

static inline void texture_names_delete(GLsizei count, const GLuint *names)
{
	while (count-- > 0) vulkan_delete(*names++);
}

static inline void texture_select(GLuint name)
{
	upload_id = name;
	upload_levels = 1;
}

static inline void texture_parameter(GLenum parameter, GLint value)
{
	if (parameter == GL_TEXTURE_MAX_LEVEL) upload_levels = value + 1;
}

static inline void texture_upload(GLenum target, unsigned level, unsigned w, unsigned h, unsigned depth,
	GLenum format, unsigned x, unsigned y, const void *data)
{
	unsigned kind = target == GL_TEXTURE_3D ? 1 : target == GL_TEXTURE_2D ? 0 : 2;
	unsigned face = kind == 2 ? target - GL_TEXTURE_CUBE_MAP_POSITIVE_X : 0;
	unsigned type = format == GL_BGRA ? 1 : format == 0x83f1 ? 2 : format == 0x83f2 ? 3 :
		format == 0x83f3 ? 4 : format == GL_RED ? 5 : 0;

	vulkan_upload(upload_id, kind, face, upload_levels, level, w, h, depth, type, x, y, data);
}

#undef glGenTextures
#define glGenTextures(n,ids) texture_names_new(n,ids)
#undef glDeleteTextures
#define glDeleteTextures(n,ids) texture_names_delete(n,ids)
#undef glBindTexture
#define glBindTexture(t,id) texture_select(id)
#undef glPixelStorei
#define glPixelStorei(p,v) ((void)0)
#undef glTexParameteri
#define glTexParameteri(t,p,v) texture_parameter(p,v)
#undef glFlush
#define glFlush() ((void)0)
#undef glGenerateMipmap
#define glGenerateMipmap(t) vulkan_mipmap(upload_id)
#undef glGetError
#define glGetError() GL_NO_ERROR
#undef glGetIntegerv
#define glGetIntegerv(p,v) (*(v) = vulkan_limit((p) == GL_MAX_3D_TEXTURE_SIZE))
#undef glTexImage2D
#define glTexImage2D(t,l,f,w,h,b,p,u,d) texture_upload(t,l,w,h,1,p,0,0,d)
#undef glTexImage3D
#define glTexImage3D(t,l,f,w,h,z,b,p,u,d) texture_upload(t,l,w,h,z,p,0,0,d)
#undef glTexSubImage2D
#define glTexSubImage2D(t,l,x,y,w,h,p,u,d) texture_upload(t,l,w,h,1,p,x,y,d)
#undef glCompressedTexImage2D
#define glCompressedTexImage2D(t,l,f,w,h,b,n,d) texture_upload(t,l,w,h,1,f,0,0,d)
#undef glCompressedTexImage3D
#define glCompressedTexImage3D(t,l,f,w,h,z,b,n,d) texture_upload(t,l,w,h,z,f,0,0,d)
