#version 440
layout(location = 0) in vec4 position;
layout(location = 1) in vec4 info;
layout(location = 2) in vec4 dimensions;
layout(location = 3) in vec4 atlas;
layout(location = 4) in vec3 alphaBackground;
layout(location = 0) out vec2 source;
layout(location = 2) out vec4 region;
layout(location = 3) out vec4 samplingInfo;
layout(location = 1) out vec3 background;
layout(location = 4) out vec3 raster;
layout(location = 5) out vec3 under;

void main() {
	gl_Position = vec4(position.xy, 0.0, 1.0);
	source = position.zw;
	background = info.rgb;
	under = alphaBackground;
	raster = vec3(atlas.z, info.w > 0.0 ? info.w : dimensions.x, atlas.w);
	region = dimensions;
	float pairs = info.w * 0.5;
	float stepX = ceil(dimensions.x * 0.5) / max(1.0, ceil(pairs));
	samplingInfo = vec4(atlas.xy, pairs, stepX);
}
