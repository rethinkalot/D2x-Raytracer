add_library(arch_ogl STATIC
    gr.c
    ogl.c
    ogl_gx.c
    ogl_fx.c
    ogl_particles.c
    )

if(OPENGLMERGE)
   target_sources(arch_ogl PRIVATE oglprog.c shieldgl.c)
endif()

include_directories(../../include ../include ../../main)

target_compile_definitions(arch_ogl PUBLIC
    DXX_VERSION_MAJORi=${PROJECT_VERSION_MAJOR}
    DXX_VERSION_MINORi=${PROJECT_VERSION_MINOR}
    DXX_VERSION_MICROi=$<IF:$<BOOL:${PROJECT_VERSION_MICRO}>,${PROJECT_VERSION_MICRO},0>
    )
