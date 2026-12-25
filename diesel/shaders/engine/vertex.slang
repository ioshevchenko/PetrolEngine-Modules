// Vertex transform interfaces.
module vertex;

public struct FrameData {
    public float4x4 mvp;
    public float4x4 world;
    public float4x4 worldIT;
    public float3   cameraPos;
    public float3   lightDir;
    public float    time;
};

public interface IVertexTransform {
    float4 transformPosition(float3 localPos, FrameData frame);
};

public struct StandardTransform : IVertexTransform {
    public float4 transformPosition(float3 localPos, FrameData frame) {
        return mul(float4(localPos, 1.0), frame.mvp);
    }
};

public struct VegetationTransform : IVertexTransform {
    public float speed;
    public float2 detailSettings;
    public float2 branchSettings;

    public float4 transformPosition(float3 localPos, FrameData frame) {
        float t = frame.time * speed;
        float bend = sin(t * detailSettings.y + localPos.x * 0.3) * detailSettings.x * 0.01;
        float branchBend = sin(t * branchSettings.y + localPos.y * 0.1) * branchSettings.x * 0.01;
        float3 bent = localPos;
        bent.x += bend;
        bent.z += branchBend;
        return mul(float4(bent, 1.0), frame.mvp);
    }
};

public struct BillboardTransform : IVertexTransform {
    public float4 transformPosition(float3 localPos, FrameData frame) {
        float3 right = float3(frame.world[0][0], frame.world[1][0], frame.world[2][0]);
        float3 up    = float3(frame.world[0][1], frame.world[1][1], frame.world[2][1]);
        float3 center = float3(frame.world[3][0], frame.world[3][1], frame.world[3][2]);
        float3 worldPos = center + right * localPos.x + up * localPos.y;
        return mul(float4(worldPos, 1.0), frame.mvp);
    }
};
