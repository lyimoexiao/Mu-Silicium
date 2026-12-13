struct Vertex
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

Vertex vs(uint vertexId : SV_VertexID)
{
    float2 uv = float2(vertexId == 1 ? 1.0 : 0.0, vertexId == 2 ? 1.0 : 0.0);
    float weight = 1.0 + uv.x + 3.0 * uv.y;
    Vertex output;
    output.position = float4(2.0 * uv.x - 1.0, 1.0 - 2.0 * uv.y, 0.25 * weight, 1.0) * weight;
    output.uv = uv;
    return output;
}

float4 ps(Vertex input) : SV_Target
{
    return float4(1.0 - input.uv.x - input.uv.y, input.uv, 1.0);
}
