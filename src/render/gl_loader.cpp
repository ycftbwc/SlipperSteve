#include "render/gl_loader.hpp"

#include <cstdio>
#include <dlfcn.h>

namespace ss::gl {

#define SS_GL_DEF(Type, Name) Type Name = nullptr;
SS_GL_LIST(SS_GL_DEF)
#undef SS_GL_DEF

bool load_all() {
    void* lib_opengl = dlopen("libOpenGL.so.0", RTLD_LAZY | RTLD_LOCAL);
    if (!lib_opengl) {
        lib_opengl = dlopen("libGL.so.1", RTLD_LAZY | RTLD_LOCAL);
    }

    auto resolve = [&](const char* sym) -> void* {
        void* p = reinterpret_cast<void*>(eglGetProcAddress(sym));
        if (!p && lib_opengl) {
            p = dlsym(lib_opengl, sym);
        }
        return p;
    };

#define SS_GL_LOAD(Type, Name) \
    Name = reinterpret_cast<Type>(resolve(#Name)); \
    if (!Name) { \
        std::fprintf(stderr, "Missing OpenGL 4.6 symbol: %s\n", #Name); \
        return false; \
    }

    SS_GL_LIST(SS_GL_LOAD)
#undef SS_GL_LOAD

    return true;
}

}  // namespace ss::gl
