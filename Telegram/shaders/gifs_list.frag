#version 440
layout(binding = 0) uniform sampler2D planes;
layout(location = 2) in vec4 region;
layout(location = 3) in vec4 samplingInfo;
layout(location = 0) in vec2 source;
layout(location = 1) in vec3 background;
layout(location = 4) in vec3 raster;
layout(location = 5) in vec3 under;
layout(location = 0) out vec4 result;

float samplePlane(vec2 origin, vec2 size, vec2 point) {
	vec2 limit = size - 0.5;
	vec2 stepUV = samplingInfo.xy;
	if (samplingInfo.z == 0.0 || raster.x >= region.y) {
		return texture(planes, (origin + clamp(point, vec2(0.5), limit)) * stepUV).r;
	}
	vec2 base = floor(point - 0.5) + 0.5;
	vec2 t = point - base;
	vec2 u = 1.0 - t;
	vec2 left = -0.6 * t * u * u;
	vec2 right = -0.6 * t * t * u;
	vec2 middle = 1.0 - left - right;
	vec2 center = base + t * (1.0 + u * (1.0 - 1.4 * u)) / middle;
	vec2 a = (origin + max(base - 1.0, vec2(0.5))) * stepUV;
	vec2 b = (origin + clamp(center, vec2(0.5), limit)) * stepUV;
	vec2 c = (origin + min(base + 2.0, limit)) * stepUV;
	vec3 w = vec3(left.x, middle.x, right.x);
	return left.y * dot(w, vec3(
		texture(planes, a).r,
		texture(planes, vec2(b.x, a.y)).r,
		texture(planes, vec2(c.x, a.y)).r))
		+ middle.y * dot(w, vec3(
			texture(planes, vec2(a.x, b.y)).r,
			texture(planes, b).r,
			texture(planes, vec2(c.x, b.y)).r))
		+ right.y * dot(w, vec3(
			texture(planes, vec2(a.x, c.y)).r,
			texture(planes, vec2(b.x, c.y)).r,
			texture(planes, c).r));
}

void main() {
	vec2 grid = floor(raster.yz + 0.5);
	vec2 uv = grid.y > 0.0
		? (floor(source * grid - 0.001) + 0.5) / grid
		: source;
	if (any(lessThan(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0)))) {
		result = vec4(background, 1.0);
		return;
	}
	vec2 size = floor(region.xy + 0.5);
	vec2 offset = floor(region.zw + 0.5);
	if (raster.x < 0.5) {
		vec2 channel = vec2(0.0, size.y);
		vec2 point = uv * size;
		vec4 color = clamp(vec4(
			samplePlane(offset, size, point),
			samplePlane(offset + channel, size, point),
			samplePlane(offset + 2.0 * channel, size, point),
			samplePlane(offset + 3.0 * channel, size, point)), 0.0, 1.0);
		result = vec4(mix(under, color.rgb, color.a), 1.0);
		return;
	}
	vec2 chroma = vec2(ceil(size.x * 0.5), floor(raster.x + 0.5));
	vec2 sampleUV = samplingInfo.z > 0.0
		? vec2((floor(uv.x * samplingInfo.z) + 0.5) * samplingInfo.w,
			uv.y * chroma.y)
		: floor(uv * size * 0.5) + 0.5;
	vec2 q = offset + vec2(0.0, size.y);
	float y = samplePlane(offset, size, uv * size) - 16.0 / 255.0;
	float u = samplePlane(q, chroma, sampleUV) - 128.0 / 255.0;
	float v = samplePlane(q + vec2(chroma.x, 0.0), chroma, sampleUV) - 128.0 / 255.0;
	result = vec4(
		1.164 * y + 1.596 * v,
		1.164 * y - 0.392 * u - 0.813 * v,
		1.164 * y + 2.017 * u,
		1.0);
}
