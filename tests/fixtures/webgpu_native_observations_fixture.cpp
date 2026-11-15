// Browser-only native observations shared by linked contract translation units.
#include "webgpu_error_scope_handoff_fixture.h"
#include "wgsl_buffer_minimum_native_fixture.h"

#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)                                             \
    && defined(WGPU_POP_ERROR_SCOPE_CALLBACK_INFO_INIT)
EM_ASYNC_JS(int,
    arpWebGpuFixtureObserveScopes,
    (std::uintptr_t handle, std::uint32_t count, std::uint32_t expectValidation),
    {
        // clang-format off
        const device = WebGPU.getJsObject(handle);
        const errors =
            await Promise.all(Array.from({length: count}, () => device.popErrorScope()));
        const rejected = errors.filter(Boolean);
        if (expectValidation) {
            if (rejected.length === 1 && rejected[0] instanceof GPUValidationError) {
                Module.print('RHI-WEBGPU-FIXTURE-EXPECTED-VALIDATION ' + rejected[0].message);
                return 1;
            }
            return 0;
        }
        if (rejected.length) {
            Module.printErr(
                'RHI-WEBGPU-FIXTURE-NATIVE-SCOPE ' + rejected.map(e => e.message).join('; '));
            return 0;
        }
        return 1;
        // clang-format on
    });
#endif

#ifdef __EMSCRIPTEN__
EM_ASYNC_JS(int,
    arpTestWgslBufferMinimum,
    (const char* code, int uniformMin, int inputMin, int outputMin),
    {
        // clang-format off

        const device = Module.preinitializedWebGPUDevice;
        const resources = [];
        const errors = [];
        async function scoped(operation, expected)
        {
            device.pushErrorScope('validation');
            let value;
            try {
                value = await operation();
            } finally {
                const error = await device.popErrorScope();
                if (!!error !== expected)
                    throw new Error(
                        'WGSL minimum native error scope mismatch: ' + (error && error.message));
                if (error)
                    errors.push(String(error.message));
            }
            return value;
        }
        try {
            const module = device.createShaderModule({code : UTF8ToString(code)});
            const compilation = await module.getCompilationInfo();
            if (compilation.messages.some(m => m.type === 'error'))
                throw new Error('WGSL minimum probe compilation rejected');
            const minima = [ uniformMin, inputMin, outputMin ];
            function layout(values)
            {
                return device.createBindGroupLayout({
                    entries : values.map((size, binding) => ({
                        binding,
                        visibility : GPUShaderStage.COMPUTE,
                        buffer : {
                            type : [ 'uniform', 'read-only-storage', 'storage' ][binding],
                            minBindingSize : size,
                            hasDynamicOffset : binding === 1
                        }
                    }))
                });
            }
            function pipeline(group)
            {
                return device.createComputePipeline({
                    layout : device.createPipelineLayout({bindGroupLayouts : [group]}),
                    compute : {module, entryPoint : 'computeMain'}
                });
            }
            for (let binding = 0; binding < minima.length; ++binding) {
                const smaller = minima.slice();
                smaller[binding]--;
                await scoped(() => pipeline(layout(smaller)), true);
            }
            const groupLayout = await scoped(() => layout(minima), false);
            const accepted = await scoped(() => pipeline(groupLayout), false);
            const alignment = device.limits.minStorageBufferOffsetAlignment;
            if (!Number.isSafeInteger(alignment) || alignment <= 0)
                throw new Error('WGSL minimum alignment unavailable');
            const bufferBytes = 3 * alignment + 2 * inputMin;
            function buffer(size, usage)
            {
                const value = device.createBuffer({size, usage});
                resources.push(value);
                return value;
            }
            const uniform = buffer(uniformMin, GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST);
            const input = buffer(bufferBytes, GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST);
            const output = buffer(outputMin, GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_SRC);
            const readback = buffer(outputMin, GPUBufferUsage.MAP_READ | GPUBufferUsage.COPY_DST);
            device.queue.writeBuffer(uniform, 0, new Uint32Array([5]));
            const values = new Uint32Array(bufferBytes / 4);
            values.fill(13);
            values.fill(42, 2 * alignment / 4, (2 * alignment + inputMin) / 4);
            device.queue.writeBuffer(input, 0, values);
            function group(groupLayout, inputSize)
            {
                return device.createBindGroup({
                    layout : groupLayout,
                    entries : [
                        {binding : 0, resource : {buffer : uniform, offset : 0, size : uniformMin}},
                        {
                            binding : 1,
                            resource : {buffer : input, offset : alignment, size : inputSize}
                        },
                        {binding : 2, resource : {buffer : output, offset : 0, size : outputMin}}
                    ]
                });
            }
            const bound = await scoped(() => group(groupLayout, inputMin), false);
            await scoped(() => {
            const encoder = device.createCommandEncoder(); const pass = encoder.beginComputePass();
            pass.setPipeline(accepted); pass.setBindGroup(0, bound, [alignment]); pass.dispatchWorkgroups(1); pass.end();
            encoder.copyBufferToBuffer(output, 0, readback, 0, outputMin); device.queue.submit([encoder.finish()]);
        }, false);
            await readback.mapAsync(GPUMapMode.READ);
            const result = new Uint32Array(readback.getMappedRange())[0];
            readback.unmap();
            if (result !== 47)
                throw new Error('WGSL minimum exact base/dynamic slice result: ' + result);
            // minBindingSize0 defers the minimum check until draw/dispatch; it is
            // never evidence that the store type has no minimum.
            const deferredLayout = await scoped(() => layout([ 0, 0, 0 ]), false);
            const deferred = await scoped(() => pipeline(deferredLayout), false);
            const short = await scoped(() => group(deferredLayout, inputMin - 4), false);
            await scoped(() => {
            const encoder = device.createCommandEncoder(); const pass = encoder.beginComputePass();
            pass.setPipeline(deferred); pass.setBindGroup(0, short, [alignment]); pass.dispatchWorkgroups(1); pass.end(); encoder.finish();
        }, true);
            await device.queue.onSubmittedWorkDone();
            Module.wgslBufferMinimumProbe = {
                uniformMin,
                inputMin,
                outputMin,
                alignment,
                result,
                expectedErrors : errors,
                originalCustody : false,
                nativeSliceAuthority : false,
                runtimeLengthNativeValidated : false
            };
            return 1;
        } catch (error) {
            Module.printErr(
                'SHADER-WGSL-MINIMUM-NATIVE-PROBE ' + String(error && error.stack || error));
            return 0;
        } finally {
            resources.forEach(resource => resource.destroy());
        }

        // clang-format on
    });
EM_ASYNC_JS(int, arpTestRuntimeArrayLength, (const char* code), {
    // clang-format off

    const device = Module.preinitializedWebGPUDevice;
    const owned = [];
    device.pushErrorScope('validation');
    try {
        const module = device.createShaderModule({code : UTF8ToString(code)});
        const compilation = await module.getCompilationInfo();
        if (compilation.messages.some(m => m.type === 'error'))
            throw new Error('Runtime length module rejected');
        const layout = device.createBindGroupLayout({
            entries : [
                {
                    binding : 0,
                    visibility : GPUShaderStage.COMPUTE,
                    buffer :
                        {type : 'read-only-storage', minBindingSize : 16, hasDynamicOffset : true}
                },
                {
                    binding : 1,
                    visibility : GPUShaderStage.COMPUTE,
                    buffer : {type : 'storage', minBindingSize : 8, hasDynamicOffset : false}
                }
            ]
        });
        const pipeline = device.createComputePipeline({
            layout : device.createPipelineLayout({bindGroupLayouts : [layout]}),
            compute : {module, entryPoint : 'computeMain'}
        });
        const alignment = device.limits.minStorageBufferOffsetAlignment;
        if (!Number.isSafeInteger(alignment) || alignment <= 0)
            throw new Error('Runtime length alignment unavailable');
        function buffer(size, usage)
        {
            const value = device.createBuffer({size, usage});
            owned.push(value);
            return value;
        }
        // Fixed authored test ceiling and intervals, independent of any RHI
        // resource quota or inferred device capacity. The actual alignment is queried.
        const input = buffer(3 * alignment + 64, GPUBufferUsage.STORAGE);
        const output = buffer(8, GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_SRC);
        const readback = buffer(8, GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ);
        const cases = [
            {bytes : 16, dynamic : 0, count : 1},
            {bytes : 32, dynamic : alignment, count : 2},
            {bytes : 36, dynamic : 0, count : 2},
            {bytes : 48, dynamic : alignment, count : 3},
            {bytes : 60, dynamic : 0, count : 3}
        ];
        const observations = [];
        for (const c of cases) {
            const group = device.createBindGroup({
                layout,
                entries : [
                    {binding : 0, resource : {buffer : input, offset : alignment, size : c.bytes}},
                    {binding : 1, resource : {buffer : output, offset : 0, size : 8}}
                ]
            });
            const encoder = device.createCommandEncoder();
            const pass = encoder.beginComputePass();
            pass.setPipeline(pipeline);
            pass.setBindGroup(0, group, [c.dynamic]);
            pass.dispatchWorkgroups(1);
            pass.end();
            encoder.copyBufferToBuffer(output, 0, readback, 0, 8);
            device.queue.submit([encoder.finish()]);
            await readback.mapAsync(GPUMapMode.READ);
            const values = new Uint32Array(readback.getMappedRange());
            const count = values[0], stride = values[1];
            readback.unmap();
            if (count !== c.count || stride !== 16)
                throw new Error('Runtime length mismatch ' + JSON.stringify({c, count, stride}));
            observations.push({
                bindingBytes : c.bytes,
                staticOffset : alignment,
                dynamicOffset : c.dynamic,
                count,
                stride
            });
        }
        await device.queue.onSubmittedWorkDone();
        const error = await device.popErrorScope();
        if (error)
            throw new Error(error.message);
        Module.runtimeLengthOperationProbe = {
            observations,
            originalCustody : false,
            nativeSliceAuthority : false,
            rhiExecutionAvailable : false
        };
        return 1;
    } catch (error) {
        Module.printErr(
            'SHADER-RUNTIME-LENGTH-NATIVE-PROBE ' + String(error && error.stack || error));
        return 0;
    } finally {
        owned.forEach(resource => resource.destroy());
    }

    // clang-format on
});
#endif
