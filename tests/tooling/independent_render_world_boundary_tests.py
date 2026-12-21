"""The independent renderer contract must compile without logical-world headers."""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]
INCLUDES = re.compile(r'^\s*#\s*include\s*"([^"\n]+)"', re.MULTILINE)
FORBIDDEN = ('scene/scene.h', 'scene/game_object.h', 'scene/component.h',
             'scene/scene_traversal_snapshot.h', 'ui/ui.h', 'ui/canvas.h')

class IndependentRenderWorldBoundaryTests(unittest.TestCase):
    def test_render_world_has_one_renderer_module_owner(self):
        self.assertFalse((ROOT / 'src' / 'presentation').exists())
        world = (ROOT / 'src/renderer/world/render_world.h').read_text(encoding='utf-8')
        self.assertIn('namespace arp::renderer', world)
        self.assertIn('class RenderWorld final', world)
        contracts = (ROOT / 'cmake/ArpRenderWorldContracts.cmake').read_text(encoding='utf-8')
        self.assertNotIn('arp_' + 'presentation_runtime', contracts)
        self.assertEqual(contracts.count('add_library(arp_render_world_contracts '), 1)
        for path in (ROOT / 'src/renderer/world').rglob('*.h'):
            source = path.read_text(encoding='utf-8')
            self.assertNotRegex(source, r'\b(?:class|struct|enum class|using)\s+\w*Presentation\w*', str(path))
            self.assertNotIn('presentation', path.name, str(path))

    def test_all_active_callers_exclude_retired_borrowed_workloads(self):
        retired = ('customTypedWorkloadPayloadRef', 'CustomTypedWorkloadPayloadRef',
                   'CustomWorkloadPayloadRef', 'renderer/runtime/render_thread.h',
                   'renderer/runtime_scene.h', 'renderer/scene_runtime_frame.h')
        visited = 0
        for directory in ('src', 'examples', 'tools'):
            for path in (ROOT / directory).rglob('*'):
                if path.suffix not in {'.h', '.cpp', '.inl', '.mm'}:
                    continue
                visited += 1
                text = path.read_text(encoding='utf-8-sig')
                for token in retired:
                    self.assertNotIn(token, text, str(path))
        self.assertGreater(visited, 500)

    def test_public_distribution_declares_existing_owned_render_apis(self):
        text = (ROOT / 'src/engine/distribution/package_manifest.h').read_text(encoding='utf-8')
        headers = text.split('manifest.publicHeaders = {', 1)[1].split('};', 1)[0]
        listed = re.findall(r'"([^"\n]+)"', headers)
        self.assertEqual(len(listed), len(set(listed)), 'Duplicate public distribution entry')
        required = ('renderer/scene/render_scene.h', 'renderer/scene/render_resource_registry.h',
                    'renderer/pipeline/owned_render_payload.h', 'renderer/ui/ui_render_scene.h',
                    'renderer/world/render_exchange.h', 'renderer/world/render_world.h',
                    'renderer/world/proxy_render_runtime.h',
                    'renderer/world/animation/animated_render_runtime.h',
                    'scene/scene_render_publisher.h',
                    '3d/animated_scene_render_publisher.h',
                    '2d/sprite_render_publisher.h', 'ui/draw_plan_lowerer.h')
        for header in required:
            self.assertIn(header, listed)
        for header in listed:
            self.assertTrue((ROOT / 'src' / header).is_file(), header)

    def test_source_binding_catalog_is_owned_by_the_scene_producer(self):
        self.assertFalse((ROOT / 'src/renderer/runtime_scene.h').exists())
        self.assertFalse((ROOT / 'src/renderer/terrain_runtime.h').exists())
        handles = (ROOT / 'src/renderer/runtime_handles.h').read_text(encoding='utf-8')
        self.assertNotRegex(handles, r'\b(?:RuntimeScene|SceneResourceBindings|TerrainRuntime)\b')
        self.assertNotIn('MeshAsset', handles)
        self.assertNotIn('core/memory', handles)
        source = (ROOT / 'src/scene/presentation/scene_resource_bindings.h').read_text(encoding='utf-8')
        self.assertIn('namespace arp::scene', source)
        self.assertIn('SCENE-RESOURCE-BINDINGS-WRONG-THREAD', source)
        for name in ('src/3d/components.h', 'src/2d/components.h', 'src/ui/ui.h'):
            text = (ROOT / name).read_text(encoding='utf-8')
            self.assertIn('renderer/runtime_handles.h', text)
            self.assertNotIn('scene_resource_bindings.h', text)

    def test_native_custom_frame_transport_never_forwards_raw_payloads(self):
        for name in ('src/platform/native/render_system_vulkan.cpp',
                     'src/platform/native/render_system_native_shared.cpp'):
            text = (ROOT / name).read_text(encoding='utf-8')
            self.assertIn('pipelineRequest.ownedPayload', text)
            self.assertNotIn('pipelineRequest.pipelinePayload', text)
            self.assertNotIn('payload().object', text)
        director = (ROOT / 'src/renderer/frame/render_frame_director.cpp').read_text(encoding='utf-8')
        self.assertNotIn('fallbackPayload.object', director)
        request = (ROOT / 'src/renderer/pipeline/render_pipeline.h').read_text(encoding='utf-8')
        self.assertNotIn('pipelinePayload', request)
        self.assertNotIn('pipelinePayload', director)
        self.assertNotIn('RENDER-ADAPTER-OWNED-PAYLOAD-REQUIRED', director)
        workload = (ROOT / 'src/renderer/pipeline/custom_render_frame_workload.h').read_text(encoding='utf-8')
        for retired in ('CustomWorkloadPayloadRef', 'CustomTypedWorkloadPayloadRef',
                        'customTypedWorkloadPayloadRef', 'const void*'):
            self.assertNotIn(retired, workload)
        self.assertIn('enabled(OwnedRenderPayload payload)', workload)
        self.assertIn('const OwnedRenderPayload& payload()', workload)

    def test_all_renderer_sources_exclude_logical_world(self):
        pending = [path for path in (ROOT / 'src/renderer').rglob('*')
                   if path.suffix in ('.h', '.cpp', '.inl', '.mm')]
        visited = set()
        forbidden = (*FORBIDDEN, 'scene/transform.h', '2d/sprite_draw_plan.h',
                     '2d/sprite_text_layout.h', 'ui/presentation/ui_startup_bundle_resource.h',
                     'scene/presentation/scene_resource_bindings.h',
                     '3d/terrain/terrain_runtime.h')
        includes = re.compile(r'^\s*#\s*include\s*[<"]([^>"\n]+)[>"]', re.MULTILINE)
        while pending:
            path = pending.pop()
            if path in visited:
                continue
            visited.add(path)
            for include in includes.findall(path.read_text(encoding='utf-8')):
                self.assertFalse(include.startswith('scene/'), f'{path}: {include}')
                self.assertNotIn(include, forbidden, str(path))
                for base in (path.parent, ROOT / 'src'):
                    target = (base / include).resolve()
                    if target.is_file():
                        canonical = target.relative_to(ROOT / 'src').as_posix()
                        self.assertFalse(canonical.startswith('scene/'), f'{path}: {canonical}')
                        self.assertNotIn(canonical, forbidden, str(path))
                        pending.append(target)
                        break
        self.assertGreater(len(visited), 500)
        self.assertFalse((ROOT / 'src/renderer/ui/sprite_text_layout.h').exists())
        self.assertFalse((ROOT / 'src/renderer/ui/ui_startup_bundle_resource.h').exists())
        self.assertFalse((ROOT / 'src/renderer/ui/ui_startup_bundle_resource.cpp').exists())

    def test_particle_view_has_no_logical_camera_or_retired_scene_model(self):
        self.assertFalse((ROOT / 'src/renderer/scene/scene.h').exists())
        pending = [ROOT / 'src/renderer/scene/scene_constants.h']
        visited = set()
        while pending:
            path = pending.pop()
            if path in visited:
                continue
            visited.add(path)
            for include in INCLUDES.findall(path.read_text(encoding='utf-8')):
                self.assertTrue(include.startswith('core/'), f'{path}: {include}')
                target = ROOT / 'src' / include
                if target.is_file():
                    pending.append(target)
        renderer = ROOT / 'src/renderer'
        retired = r'\b(?:SceneInstance|SceneDrawItem|SceneDrawList|buildSceneDrawList|sphereVisibleToCamera)\b'
        for path in renderer.rglob('*'):
            if path.suffix in ('.h', '.cpp', '.inl', '.mm'):
                self.assertNotRegex(path.read_text(encoding='utf-8'), retired, str(path))

    def test_terrain_scene_adapters_are_producer_owned(self):
        for stem in ('terrain_scene_binding', 'scene_terrain_preparation'):
            for extension in ('.h', '.cpp'):
                self.assertFalse((ROOT / 'src/renderer' / (stem + extension)).exists())
                self.assertTrue((ROOT / 'src/3d/terrain/integration' / (stem + extension)).exists())
        cmake = (ROOT / 'CMakeLists.txt').read_text(encoding='utf-8')
        renderer_sources = cmake.split('add_library(arp_renderer\n', 1)[1].split(')', 1)[0]
        self.assertNotIn('terrain_scene_binding', renderer_sources)
        self.assertNotIn('scene_terrain_preparation', renderer_sources)
        # GPU consumption may not import these scene-owner adapters indirectly.
        for directory in ('src/renderer', 'src/rhi', 'src/platform'):
            for path in (ROOT / directory).rglob('*'):
                if path.suffix not in ('.h', '.cpp', '.inl', '.mm'):
                    continue
                for include in INCLUDES.findall(path.read_text(encoding='utf-8')):
                    self.assertNotIn(include, (
                        '3d/terrain/integration/terrain_scene_binding.h',
                        '3d/terrain/integration/scene_terrain_preparation.h'), str(path))

    def test_render_frame_intent_keeps_no_scene_borrows(self):
        pending = [ROOT / 'src/renderer/frame/render_frame_intent.h']
        visited = set()
        while pending:
            path = pending.pop()
            if path in visited:
                continue
            visited.add(path)
            for include in INCLUDES.findall(path.read_text(encoding='utf-8')):
                self.assertNotIn(include, FORBIDDEN, f'{path}: {include}')
                self.assertNotIn(include, ('renderer/scene_runtime_frame.h',
                                           '3d/scene_3d_render_queue.h',
                                           '2d/scene_2d_render_queue.h'), f'{path}: {include}')
                target = ROOT / 'src' / include
                if target.is_file():
                    pending.append(target)
        self.assertIn(ROOT / 'src/renderer/scene_runtime_frame_report.h', visited)
        intent = (ROOT / 'src/renderer/frame/render_frame_intent.h').read_text(encoding='utf-8')
        self.assertNotIn('traversalSnapshot', intent)
        self.assertNotRegex(intent, r'const\s+void\s*\*')

    def test_owned_custom_payload_include_closure(self):
        pending = [ROOT / 'src/renderer/pipeline/owned_render_payload.h',
                   ROOT / 'src/renderer/pipeline/custom_render_frame_workload.h',
                   ROOT / 'src/renderer/pipeline/scene_runtime_pipeline_payload.h']
        visited = set()
        while pending:
            path = pending.pop()
            if path in visited:
                continue
            visited.add(path)
            for include in INCLUDES.findall(path.read_text(encoding='utf-8')):
                self.assertNotIn(include, FORBIDDEN, f'{path}: {include}')
                target = ROOT / 'src' / include
                if target.is_file():
                    pending.append(target)
        storage = (ROOT / 'src/renderer/pipeline/owned_render_payload.h').read_text(encoding='utf-8')
        self.assertNotRegex(storage, r'const\s+void\s*\*')
        self.assertNotIn('std::function', storage)
        self.assertGreater(len(visited), 8)

    def test_payload_adapter_public_api_is_owning(self):
        pending = [ROOT / 'src/renderer/frame/render_frame_payload_adapter.h',
                   ROOT / 'src/renderer/frame/render_frame_payload_adapter.cpp']
        visited = set()
        while pending:
            path = pending.pop()
            if path in visited:
                continue
            visited.add(path)
            for include in INCLUDES.findall(path.read_text(encoding='utf-8')):
                self.assertNotIn(include, FORBIDDEN, f'{path}: {include}')
                self.assertNotEqual(include, 'renderer/pipeline/custom_render_frame_workload.h')
                target = ROOT / 'src' / include
                if target.is_file():
                    pending.append(target)
        public = (ROOT / 'src/renderer/frame/render_frame_payload_adapter.h').read_text(encoding='utf-8')
        self.assertNotIn('CustomWorkloadPayloadRef', public)
        self.assertNotRegex(public, r'const\s+void\s*\*')
        self.assertIn('const OwnedRenderPayload&', public)

    def test_ui_gpu_include_closure(self):
        pending = [ROOT / 'src' / name for name in (
            'renderer/ui/ui_draw_commands.h',
            'renderer/ui/ui_draw_plan.h',
            'renderer/ui/ui_text_layout.h',
            'renderer/ui/ui_text_atlas.h',
            'renderer/ui/ui_atlas_runtime.h',
            'renderer/gui/gui_ordered_renderer.h',
            'renderer/gui/gui_ordered_renderer.cpp',
            'renderer/gui/bitmap_text_resolver.h')]
        visited = set()
        while pending:
            path = pending.pop()
            if path in visited:
                continue
            visited.add(path)
            for include in INCLUDES.findall(path.read_text(encoding='utf-8')):
                self.assertNotIn(include, FORBIDDEN, f'{path}: {include}')
                self.assertNotEqual(include, 'ui/draw_plan_lowerer.h', f'{path}: {include}')
                for base in (path.parent, ROOT / 'src'):
                    target = base / include
                    if target.is_file():
                        pending.append(target)
                        break
        self.assertGreater(len(visited), 20)

    def test_renderer_include_closure(self):
        pending = [ROOT / 'src/renderer/scene/render_scene.h',
                   ROOT / 'src/renderer/scene/render_scene.cpp',
                   ROOT / 'src/renderer/scene/render_spatial_index.h']
        visited = set()
        while pending:
            path = pending.pop()
            if path in visited:
                continue
            visited.add(path)
            text = path.read_text(encoding='utf-8')
            for include in INCLUDES.findall(text):
                self.assertNotIn(include, FORBIDDEN, f'{path}: {include}')
                target = ROOT / 'src' / include
                if target.is_file():
                    pending.append(target)
        self.assertGreater(len(visited), 8)

    def test_sprite_gpu_input_is_owned_and_scene_free(self):
        pending = [ROOT / 'src/renderer/scene_2d_renderer.h',
                   ROOT / 'src/renderer/scene_2d_renderer.cpp',
                   ROOT / 'src/renderer/scene_2d_ordered.cpp',
                   ROOT / 'src/renderer/sprites/sprite_scene_packet.h',
                   ROOT / 'src/renderer/scene_2d_pipeline.h']
        visited = set()
        while pending:
            path = pending.pop()
            if path in visited:
                continue
            visited.add(path)
            for include in INCLUDES.findall(path.read_text(encoding='utf-8')):
                self.assertNotIn(include, FORBIDDEN, f'{path}: {include}')
                self.assertNotIn(include, ('2d/sprite_draw_plan.h', 'scene/transform.h',
                                           'resource/resource_manager.h'), f'{path}: {include}')
                target = ROOT / 'src' / include
                if target.is_file():
                    pending.append(target)
        self.assertGreater(len(visited), 8)
        pipeline = (ROOT / 'src/renderer/scene_2d_pipeline.h').read_text(encoding='utf-8')
        self.assertNotIn('pipelinePayload', pipeline)

    def test_surface_geometry_gpu_input_has_no_logical_world(self):
        pending = [ROOT / 'src' / name for name in (
            'renderer/pipeline/scene_opaque_producer.h',
            'renderer/pipeline/scene_opaque_producer.cpp',
            'renderer/pipeline/scene_pbr_producer.h',
            'renderer/pipeline/scene_pbr_producer.cpp',
            'renderer/scene/surface_mesh_resource.h',
            'renderer/scene/surface_mesh_resource_capture.h')]
        visited = set()
        while pending:
            path = pending.pop()
            if path in visited:
                continue
            visited.add(path)
            source = path.read_text(encoding='utf-8')
            for include in INCLUDES.findall(source):
                self.assertNotIn(include, FORBIDDEN, f'{path}: {include}')
                self.assertNotIn(include, ('scene/transform.h', '3d/scene_3d_render_queue.h',
                                           'renderer/runtime_scene.h'), f'{path}: {include}')
                target = ROOT / 'src' / include
                if target.is_file():
                    pending.append(target)
        for name in ('scene_opaque_producer.h', 'scene_pbr_producer.h'):
            source = (ROOT / 'src/renderer/pipeline' / name).read_text(encoding='utf-8')
            self.assertIn('const RenderDrawPacket&', source)
            self.assertNotIn('SceneOpaqueMeshBinding', source)
            self.assertNotIn('GameObject', source)
        self.assertGreater(len(visited), 20)

        for name in ('scene_pbr_producer.h', 'scene_pbr_producer.cpp'):
            source = (ROOT / 'src/renderer/pipeline' / name).read_text(encoding='utf-8')
            self.assertNotIn('ResourceManager', source)
            self.assertNotIn('ResourceHandle<', source)
            self.assertNotIn('publication->validateCurrent(', source)

    def test_cloud_gpu_input_has_no_logical_world_or_source_queries(self):
        pending = [ROOT / 'src' / name for name in (
            'renderer/volumetric_cloud/volumetric_cloud_feature.h',
            'renderer/volumetric_cloud/volumetric_cloud_feature.cpp',
            'renderer/pipeline/scene_opaque_cloud_composition.h',
            'renderer/pipeline/scene_opaque_cloud_composition.cpp',
            'renderer/pipeline/scene_pbr_cloud_composition.h',
            'renderer/pipeline/scene_pbr_cloud_composition.cpp')]
        visited = set()
        while pending:
            path = pending.pop()
            if path in visited:
                continue
            visited.add(path)
            for include in INCLUDES.findall(path.read_text(encoding='utf-8')):
                self.assertNotIn(include, FORBIDDEN, f'{path}: {include}')
                self.assertNotIn(include, ('3d/scene_3d_render_queue.h',
                                           '3d/cloud_render_capture.h'), f'{path}: {include}')
                target = ROOT / 'src' / include
                if target.is_file():
                    pending.append(target)
        self.assertGreater(len(visited), 20)
        feature = (ROOT / 'src/renderer/volumetric_cloud/volumetric_cloud_feature.cpp').read_text(encoding='utf-8')
        self.assertNotIn('validateCurrent(', feature)
        self.assertNotIn('Scene3DRenderQueue', feature)
        self.assertNotIn('ResourceManager', feature)
        pending = [ROOT / 'src/renderer/volumetric_cloud/volumetric_cloud_feature.cpp']
        visited = set()
        while pending:
            path = pending.pop()
            if path in visited:
                continue
            visited.add(path)
            for include in INCLUDES.findall(path.read_text(encoding='utf-8')):
                self.assertNotEqual(include, 'resource/resource_manager.h', f'{path}: {include}')
                target = ROOT / 'src' / include
                if target.is_file():
                    pending.append(target)


    def test_fog_gpu_input_has_no_logical_world(self):
        pending = [ROOT / 'src' / name for name in (
            'renderer/volumetric_fog/fog_contract.h',
            'renderer/volumetric_fog/fog_contract.cpp',
            'renderer/volumetric_fog/volumetric_fog_feature.h',
            'renderer/volumetric_fog/volumetric_fog_feature.cpp',
            'renderer/scene/render_fog_resource.h')]
        visited = set()
        while pending:
            path = pending.pop()
            if path in visited:
                continue
            visited.add(path)
            for include in INCLUDES.findall(path.read_text(encoding='utf-8')):
                self.assertNotIn(include, FORBIDDEN, f'{path}: {include}')
                self.assertNotIn(include, ('3d/scene_3d_render_queue.h',
                    '3d/fog_components.h', '3d/fog_render_capture.h',
                    'scene/transform.h', 'resource/resource_manager.h'), f'{path}: {include}')
                target = ROOT / 'src' / include
                if target.is_file():
                    pending.append(target)
        self.assertGreater(len(visited), 20)
        source = (ROOT / 'src/renderer/volumetric_fog/volumetric_fog_feature.h').read_text(encoding='utf-8')
        self.assertIn('RenderEnvironment environment', source)
        self.assertNotIn('Scene3DLightBinding', source)
        self.assertNotIn('GameObjectId', source)

    def test_scene_runtime_planning_include_closure(self):
        pending = [ROOT / 'src' / name for name in (
            'renderer/scene_runtime_frame_rhi_planner.h',
            'renderer/scene_runtime_frame_rhi_planner.cpp',
            'renderer/pipeline/scene_runtime_pipeline_payload.h',
            'renderer/pipeline/scene_runtime_pipeline_payload.cpp',
            'renderer/pipeline/scene_runtime_pipeline_rhi_parity.h',
            'renderer/pipeline/scene_runtime_pipeline_rhi_parity.cpp',
            'renderer/frame/scene_runtime_payload_adapter.cpp',
            'renderer/frame/scene_runtime_world_ui_pass_provider.cpp',
            'renderer/frame/render_frame_director.h',
            'renderer/frame/render_frame_director.cpp')]
        visited = set()
        while pending:
            path = pending.pop()
            if path in visited:
                continue
            visited.add(path)
            for include in INCLUDES.findall(path.read_text(encoding='utf-8')):
                self.assertNotIn(include, FORBIDDEN, f'{path}: {include}')
                self.assertNotIn(include, ('3d/scene_3d_render_queue.h',
                    '2d/scene_2d_render_queue.h',
                    'scene/presentation/scene_runtime_metadata.h'), f'{path}: {include}')
                self.assertFalse(include.startswith('tests/'), f'{path}: {include}')
                for base in (path.parent, ROOT / 'src'):
                    target = base / include
                    if target.is_file():
                        pending.append(target)
                        break
        self.assertGreater(len(visited), 40)
        payload = (ROOT / 'src/renderer/pipeline/scene_runtime_pipeline_payload.h').read_text(encoding='utf-8')
        self.assertIn('std::optional<RendererSceneRuntimeFrame> rendererFrame', payload)
        for source_borrow in ('traversalSnapshot', 'resolvedCameras', 'scene3DQueue',
                              'scene2DQueue', 'uiQueue'):
            self.assertNotIn(source_borrow, payload)

    def test_scene_runtime_source_adapter_and_empty_draw_are_retired(self):
        for old in ('renderer/scene_runtime_frame.h', 'renderer/scene_runtime_frame.cpp',
                    'renderer/pipeline/scene_runtime_render_pipeline.h',
                    'renderer/pipeline/scene_runtime_render_pipeline.cpp'):
            self.assertFalse((ROOT / 'src' / old).exists(), old)
        for path in (ROOT / 'src/renderer').rglob('*'):
            if path.suffix not in ('.h', '.cpp'):
                continue
            for include in INCLUDES.findall(path.read_text(encoding='utf-8-sig')):
                self.assertNotEqual(include, 'scene/presentation/scene_runtime_metadata.h', str(path))
                self.assertFalse(include.startswith('tests/fixtures/scene_runtime_null'), str(path))
        cmake = (ROOT / 'cmake/ArpSceneRuntimePlanning.cmake').read_text(encoding='utf-8')
        self.assertIn('add_library(arp_scene_runtime_metadata STATIC', cmake)
        self.assertIn('add_library(arp_scene_runtime_null_fixture STATIC', cmake)

    def test_director_does_not_turn_declarations_into_empty_gpu_passes(self):
        source = (ROOT / 'src/renderer/frame/render_frame_director.cpp').read_text(encoding='utf-8')
        self.assertNotIn('recordPassDeclaration', source)
        self.assertNotIn('.addPass(', source)
        self.assertNotIn('.execute(', source)
        self.assertIn('RENDER-FRAME-PREPARED-PLAN-MISSING', source)
        self.assertIn('RENDER-FRAME-DRAW-ARGUMENTS-MISSING', source)
        self.assertIn('RENDER-FRAME-EXECUTABLE-SUBMIT-MISSING', source)
        self.assertIn('buildRendererRhiFramePlan(config.framePlanBridge, framePlan)', source)

    def test_ui_scene_draw_inputs_have_no_source_world(self):
        pending = [ROOT / 'src' / name for name in (
            'renderer/ui/ui_draw_resource.h', 'renderer/ui/ui_scene_draw_input.h',
            'renderer/ui/ui_render_scene.h')]
        visited = set()
        while pending:
            path = pending.pop()
            if path in visited:
                continue
            visited.add(path)
            for include in INCLUDES.findall(path.read_text(encoding='utf-8')):
                self.assertNotIn(include, FORBIDDEN, f'{path}: {include}')
                self.assertNotEqual(include, 'resource/resource_manager.h', f'{path}: {include}')
                target = ROOT / 'src' / include
                if target.is_file():
                    pending.append(target)
        self.assertGreater(len(visited), 20)
        workload = (ROOT / 'src/renderer/pipeline/custom_render_frame_workload.h').read_text(encoding='utf-8')
        for name in ('CustomGuiGraphPayload', 'CustomUiGraphPayload'):
            fields = workload.split(f'struct {name} {{', 1)[1].split('};', 1)[0]
            self.assertIn('UiSceneDrawInput draws', fields)
            self.assertNotIn('*', fields)
        for relative in ('src/platform/native/render_system_vulkan.cpp',
                         'src/platform/native/render_system_native_shared.cpp'):
            source = (ROOT / relative).read_text(encoding='utf-8')
            self.assertIn('draws = std::move(draws)', source)
            self.assertNotIn('[&, guiPayload, uiPayload]', source)
            self.assertNotIn('uiPayload->loweredPlan', source)

    def test_particle_gpu_input_has_no_mutable_source(self):
        pending = [ROOT / 'src' / name for name in (
            'renderer/particles/particle_types.h', 'renderer/particles/particle_texture_data.h',
            'renderer/particles/particle_render_resource.h', 'renderer/particles/particle_scene_draw_input.h',
            'renderer/particles/particle_renderer.h', 'renderer/particles/particle_draw_plan.h',
            'renderer/pipeline/custom_render_frame_workload.h')]
        visited = set()
        while pending:
            path = pending.pop()
            if path in visited:
                continue
            visited.add(path)
            for include in INCLUDES.findall(path.read_text(encoding='utf-8')):
                self.assertNotIn(include, FORBIDDEN, f'{path}: {include}')
                self.assertNotIn(include, ('resource/resource_manager.h',
                    'renderer/particles/particle_system.h',
                    'renderer/particles/particle_texture_resource.h'), f'{path}: {include}')
                for base in (path.parent, ROOT / 'src'):
                    target = base / include
                    if target.is_file():
                        pending.append(target)
                        break
        self.assertGreater(len(visited), 30)
        workload = (ROOT / 'src/renderer/pipeline/custom_render_frame_workload.h').read_text(encoding='utf-8')
        payload = workload.split('struct CustomParticleGraphPayload {', 1)[1].split('};', 1)[0]
        self.assertIn('ParticleSceneDrawInput draws', payload)
        self.assertNotIn('*', payload)
        self.assertIn('kCustomParticleGraphPayloadVersion = 5u', workload)
        for relative in ('src/platform/native/render_system_vulkan.cpp',
                         'src/platform/native/render_system_native_shared.cpp'):
            source = (ROOT / relative).read_text(encoding='utf-8')
            self.assertIn('draws = std::move(draws)', source)
            for member in ('particleInstances', 'scene', 'texture', 'particleSystem'):
                self.assertNotIn(f'particlePayload->{member}', source)

    def test_particle_recording_consumes_only_prepared_resources(self):
        source = (ROOT / 'src/renderer/particles/particle_renderer.cpp').read_text(encoding='utf-8')
        recording = source.split('RendererResult ParticleRenderer::recordPass(', 1)[1]
        for mutation in ('writeBuffer', 'writeIndexBuffer', 'createBuffer', 'createTexture',
                         'allocateDescriptorSet', 'uploadTexture', 'device_.', 'wait('):
            self.assertNotIn(mutation, recording)
        self.assertIn('const PreparedParticleFrame& prepared', recording)
        for relative in ('src/platform/native/render_system_vulkan.cpp',
                         'src/platform/native/render_system_native_shared.cpp'):
            platform = (ROOT / relative).read_text(encoding='utf-8')
            self.assertIn('particleRenderer->prepareFrame(', platform)
            self.assertIn('preparedParticles = std::move(preparedParticles)', platform)
            self.assertTrue(re.search(r'recordPass\(\s*graphContext,\s*frameContext,\s*preparedParticles\)', platform), relative)

    def test_particle_renderer_has_only_prepared_recording(self):
        source = (ROOT / 'src/renderer/particles/particle_renderer.h').read_text(encoding='utf-8')
        self.assertNotIn('particle_frame_preparation.inl', source)
        self.assertFalse((ROOT / 'src/renderer/particles/particle_frame_preparation.inl').exists())
        cmake = (ROOT / 'CMakeLists.txt').read_text(encoding='utf-8')
        self.assertIn('src/renderer/particles/particle_renderer.cpp', cmake)
        for legacy in ('ParticleTextureBinding', 'prepareTexture(', 'drawFrame(',
                       'recordFrameSet(', 'ensureTextureDescriptor(', 'uploadBuffer_',
                       'uploadedTextures_', 'descriptorSets_', 'maxUploadBytes_'):
            self.assertNotIn(legacy, source)
        self.assertIn('const PreparedParticleFrame& prepared', source)
        creation = source.split('RendererResult create(', 1)[1].split('const rhi::RenderPipeline*', 1)[0]
        self.assertNotIn('createBuffer(', creation)
        self.assertNotIn('allocateDescriptorSet(', creation)
        self.assertFalse((ROOT / 'src/renderer/particles/particle_rhi_draw_commands.h').exists())

    def test_transport_remains_domain_free(self):
        for file in ('spsc_latest_value.h', 'spsc_event_queue.h'):
            path = ROOT / 'src/core/concurrency' / file
            for include in INCLUDES.findall(path.read_text(encoding='utf-8')):
                self.assertTrue(include.startswith('core/'), f'{path}: {include}')

    def test_render_world_runtime_include_closure(self):
        pending = [ROOT / 'src/renderer/world/render_world.h',
                   ROOT / 'src/renderer/world/render_world_objects.h',
                   ROOT / 'src/renderer/world/render_exchange.h',
                   ROOT / 'src/renderer/world/proxy_render_runtime.h',
                   ROOT / 'src/renderer/world/animation/animated_render_state.h',
                   ROOT / 'src/renderer/world/animation/animated_render_runtime.h',
                   ROOT / 'src/renderer/world/animation/animation_intent_validation.h']
        visited = set()
        while pending:
            path = pending.pop()
            if path in visited:
                continue
            visited.add(path)
            for include in INCLUDES.findall(path.read_text(encoding='utf-8')):
                self.assertNotIn(include, FORBIDDEN, f'{path}: {include}')
                self.assertNotIn('scene_presentation_publisher', include)
                self.assertFalse(include.startswith(('scene/', 'platform/')), f'{path}: {include}')
                # These two existing 3D contracts contain only cloud/fog values;
                # their full transitive closure is checked by this same walk.
                if include.startswith('3d/'):
                    self.assertIn(include, ('3d/cloud_types.h', '3d/fog_types.h'),
                                  f'{path}: {include}')
                self.assertNotIn(include, ('resource/resource_manager.h', 'ui/ui.h'))
                target = ROOT / 'src' / include
                if target.is_file():
                    pending.append(target)
        self.assertGreater(len(visited), 8)

    def test_blocking_render_thread_is_not_a_production_api(self):
        self.assertFalse((ROOT / 'src/renderer/runtime/render_thread.h').exists())
        for path in (ROOT / 'src').rglob('*'):
            if path.suffix in {'.h', '.cpp'}:
                for include in INCLUDES.findall(path.read_text(encoding='utf-8-sig')):
                    self.assertNotIn('legacy_render_thread', include, str(path))

    def test_shared_animator_playback_is_independent_of_scene(self):
        pending = [ROOT / 'src/animation/animator_playback.h',
                   ROOT / 'src/animation/animator_playback_asset.h']
        visited = set()
        while pending:
            path = pending.pop()
            if path in visited:
                continue
            visited.add(path)
            for include in INCLUDES.findall(path.read_text(encoding='utf-8')):
                self.assertNotIn(include, FORBIDDEN, f'{path}: {include}')
                self.assertFalse(include.startswith(('scene/', '3d/', 'renderer/', 'platform/')),
                                 f'{path}: {include}')
                target = ROOT / 'src' / include
                if target.is_file():
                    pending.append(target)
        self.assertGreater(len(visited), 8)
        component = (ROOT / 'src/3d/animator_component.cpp').read_text(encoding='utf-8')
        self.assertIn('playback_->evaluate(', component)
        for duplicate in ('animator_->advance(', 'animator_->playState(', 'player_->update('):
            self.assertNotIn(duplicate, component)

    def test_skin_resources_and_capture_exclude_logical_world(self):
        pending = [ROOT / 'src' / name for name in (
            'renderer/scene/skin_mesh_resource.h', 'renderer/scene/skin_pose_resource.h',
            'renderer/scene/skin_rig_resource.h',
            'renderer/world/animation/animation_pose_capture.h',
            'renderer/world/animation/animation_rig_capture.h',
            'renderer/world/animation/animated_render_object.h')]
        visited = set()
        while pending:
            path = pending.pop()
            if path in visited:
                continue
            visited.add(path)
            for include in INCLUDES.findall(path.read_text(encoding='utf-8')):
                self.assertNotIn(include, FORBIDDEN, f'{path}: {include}')
                self.assertFalse(include.startswith(('scene/', '3d/', 'platform/')),
                                 f'{path}: {include}')
                self.assertNotIn(include, ('resource/resource_manager.h', 'ui/ui.h'))
                target = ROOT / 'src' / include
                if target.is_file():
                    pending.append(target)
        self.assertGreater(len(visited), 20)

if __name__ == '__main__':
    unittest.main()
