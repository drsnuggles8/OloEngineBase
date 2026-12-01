#include "OloEnginePCH.h"
#include "OloEngine/Scene/ScenePipelineContent.h"

#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Scene.h"

namespace OloEngine
{
    TArray<Ref<Shader>> NoteScenePipelineContent(const Scene& scene)
    {
        TArray<Ref<Shader>> programs;
        if (!Renderer3D::IsInitialized())
            return programs;

        const auto keep = [&programs](const Ref<Shader>& program)
        {
            if (program && !programs.Contains(program))
                programs.Add(program);
        };
        const auto note = [&keep](const Renderer3D::ContentRoute& route)
        {
            if (!route.Program)
                return;
            Renderer3D::NoteContentRoute(route);
            keep(route.Program);
        };
        const auto noteCaster = [&keep](const Ref<Shader>& program)
        {
            Renderer3D::NoteShadowCasterProgram(program);
            keep(program);
        };

        // Terrain: the heightfield patches (three control points on every
        // path Scene draws them through) and, with voxels on, the mesher's
        // program. A cubic-voxel terrain may hide its heightfield once its
        // quads exist; noting both is the cost of not knowing that yet.
        const auto terrainShader = Renderer3D::GetTerrainPBRShader();
        const auto terrainView = scene.GetAllEntitiesWith<TransformComponent, TerrainComponent>();
        for (const auto entity : terrainView)
        {
            const auto& terrain = terrainView.get<TerrainComponent>(entity);
            note(Renderer3D::SelectSurfaceRoute(terrainShader, 3));
            if (terrain.m_VoxelEnabled)
            {
                const auto voxelShader = terrain.m_VoxelMesher == VoxelMesherKind::GreedyCubic
                                             ? Renderer3D::GetVoxelGreedyPBRShader()
                                             : Renderer3D::GetVoxelPBRShader();
                note(Renderer3D::SelectSurfaceRoute(voxelShader, 0));
            }
        }

        // Foliage (drawn only on a terrain): every layer's near draw is the
        // billboard program's route (the card, or the authored mesh); a layer
        // that asks for an impostor draws its far field with the impostor's.
        const auto foliageView = scene.GetAllEntitiesWith<TransformComponent, TerrainComponent, FoliageComponent>();
        for (const auto entity : foliageView)
        {
            const auto& foliage = foliageView.get<FoliageComponent>(entity);
            if (!foliage.m_Enabled)
                continue;
            for (const FoliageLayer& layer : foliage.m_Layers)
            {
                if (!layer.Enabled)
                    continue;
                bool billboard = false;
                note(Renderer3D::SelectFoliageRoute(billboard));
                // Its shadow casters (AddFoliageShadowCaster notes both): the
                // layers' depth program, and the impostor card's.
                if (layer.CastShadows)
                    noteCaster(Renderer3D::GetFoliageDepthShader());
                if (layer.UseImpostor)
                {
                    bool impostor = true;
                    note(Renderer3D::SelectFoliageRoute(impostor));
                    if (layer.CastShadows)
                        noteCaster(Renderer3D::GetFoliageImpostorDepthShader());
                }
            }
        }

        // Water surfaces.
        const auto waterView = scene.GetAllEntitiesWith<TransformComponent, WaterComponent>();
        for (const auto entity : waterView)
        {
            if (waterView.get<WaterComponent>(entity).m_Enabled)
            {
                note(Renderer3D::SelectWaterRoute());
                break;
            }
        }
        return programs;
    }
} // namespace OloEngine
