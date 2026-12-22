# Patches SDL 3.4.16's Direct3D 12 backend (src/gpu/d3d12/SDL_gpu_d3d12.c),
# which writes a draw's descriptors past the end of its 2048-sampler heap
# (libsdl-org/SDL#16369, open as of 3.4.16); on NVIDIA that crashes the driver.
# A draw whose tables might not fit now takes fresh heaps first and rewrites
# every table, since tables in the old heaps stop being valid. Remove this
# when an SDL release fixes the issue.
function(_recomp_sdl3_replace var from to)
    string(FIND "${${var}}" "${from}" first)
    string(FIND "${${var}}" "${from}" last REVERSE)
    if(first EQUAL -1 OR NOT first EQUAL last)
        message(FATAL_ERROR "SDL3 D3D12 patch expected one '${from}'")
    endif()
    string(REPLACE "${from}" "${to}" result "${${var}}")
    set(${var} "${result}" PARENT_SCOPE)
endfunction()

# Saves the pristine file to <file>.orig on first patch and writes <file> only when
# changed, so reconfigures neither rebuild SDL3.dll nor need the release tarball again.
function(recomp_patch_sdl3_d3d12 file)
    set(orig "${file}.orig")
    if(EXISTS "${orig}")
        file(READ "${orig}" text)
    else()
        file(READ "${file}" text)
        set(pristine "${text}")
    endif()
    # shortcut: compute binds only switch heaps instead of overrunning; nothing here dispatches compute.
    _recomp_sdl3_replace(text [=[    if (commandBuffer->gpuDescriptorHeaps[heapType]->currentDescriptorIndex >= commandBuffer->gpuDescriptorHeaps[heapType]->maxDescriptors) {]=] [=[    if (commandBuffer->gpuDescriptorHeaps[heapType]->currentDescriptorIndex + resourceHandleCount > commandBuffer->gpuDescriptorHeaps[heapType]->maxDescriptors) {]=])
    _recomp_sdl3_replace(text [=[    D3D12GraphicsPipeline *graphicsPipeline = commandBuffer->currentGraphicsPipeline;

    /* Acquire GPU descriptor heaps if we haven't yet */
    if (commandBuffer->gpuDescriptorHeaps[0] == NULL) {
        D3D12_INTERNAL_SetGPUDescriptorHeaps(commandBuffer);
    }
]=] [=[    D3D12GraphicsPipeline *graphicsPipeline = commandBuffer->currentGraphicsPipeline;
    D3D12DescriptorHeap **heaps = commandBuffer->gpuDescriptorHeaps;
    Uint32 samplerCount = graphicsPipeline->header.num_vertex_samplers + graphicsPipeline->header.num_fragment_samplers;
    Uint32 viewCount = samplerCount +
        graphicsPipeline->header.num_vertex_storage_textures + graphicsPipeline->header.num_vertex_storage_buffers +
        graphicsPipeline->header.num_fragment_storage_textures + graphicsPipeline->header.num_fragment_storage_buffers;

    /* Acquire GPU descriptor heaps if we haven't yet, or fresh ones if every
       table might not fit. Patched by doa2u-re (libsdl-org/SDL#16369): tables
       in the old heaps are no longer valid, so rewrite them all. */
    if (heaps[D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV] == NULL ||
        heaps[D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV]->currentDescriptorIndex + viewCount > heaps[D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV]->maxDescriptors ||
        heaps[D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER]->currentDescriptorIndex + samplerCount > heaps[D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER]->maxDescriptors) {
        D3D12_INTERNAL_SetGPUDescriptorHeaps(commandBuffer);
        commandBuffer->needVertexSamplerBind = true;
        commandBuffer->needVertexStorageTextureBind = true;
        commandBuffer->needVertexStorageBufferBind = true;
        commandBuffer->needFragmentSamplerBind = true;
        commandBuffer->needFragmentStorageTextureBind = true;
        commandBuffer->needFragmentStorageBufferBind = true;
    }
]=])
    if(NOT EXISTS "${orig}")
        file(WRITE "${orig}" "${pristine}")
    endif()
    file(READ "${file}" old)
    if(NOT old STREQUAL text)
        file(WRITE "${file}" "${text}")
    endif()
endfunction()
