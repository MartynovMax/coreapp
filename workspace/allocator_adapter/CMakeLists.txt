add_library(coreapp_allocator_adapter STATIC adapter.cpp)

# TODO: Add your allocator's dependencies to this target.
# The launcher sets COREAPP_ALLOCATOR_PROJECT when you pass --project-root.
# target_include_directories(coreapp_allocator_adapter PRIVATE "${COREAPP_ALLOCATOR_PROJECT}/include")
# target_sources(coreapp_allocator_adapter PRIVATE "${COREAPP_ALLOCATOR_PROJECT}/src/allocator.cpp")
# target_link_libraries(coreapp_allocator_adapter PRIVATE your_allocator_target)
