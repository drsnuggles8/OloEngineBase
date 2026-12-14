#include "OloEnginePCH.h"
#include "OloEngine/Scene/PrimitiveMesh.h"

#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/MeshSource.h"

namespace OloEngine
{
    Ref<MeshSource> SharedPrimitiveSource(MeshPrimitive primitive)
    {
        using Kind = MeshPrimitives::SharedDefault;
        Ref<Mesh> mesh;
        switch (primitive)
        {
            case MeshPrimitive::Cube:
                mesh = MeshPrimitives::CreateSharedDefault(Kind::Cube);
                break;
            case MeshPrimitive::Sphere:
                mesh = MeshPrimitives::CreateSharedDefault(Kind::Sphere);
                break;
            case MeshPrimitive::Plane:
                mesh = MeshPrimitives::CreateSharedDefault(Kind::Plane);
                break;
            case MeshPrimitive::Cylinder:
                mesh = MeshPrimitives::CreateSharedDefault(Kind::Cylinder);
                break;
            case MeshPrimitive::Cone:
                mesh = MeshPrimitives::CreateSharedDefault(Kind::Cone);
                break;
            case MeshPrimitive::Icosphere:
                mesh = MeshPrimitives::CreateSharedDefault(Kind::Icosphere);
                break;
            case MeshPrimitive::Torus:
                mesh = MeshPrimitives::CreateSharedDefault(Kind::Torus);
                break;
            default:
                return nullptr;
        }
        return mesh ? mesh->GetMeshSource() : nullptr;
    }
} // namespace OloEngine
