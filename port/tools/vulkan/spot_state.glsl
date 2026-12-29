	/* struct vulkan_spots in the model and ground receiver blocks */
	mat4 spot_frames[3];
	vec4 spot_colors[3], spot_origins[3], spot_crops[2];
	int spot_mask, spot_flash_slots, spot_soft, spot_padding;

	/* struct vulkan_sun. The four image handles follow the shader data. */
	mat4 sun_frame;
	vec4 sun_color_radius, sun_region[4], sun_eye, sun_detail, sun_close, sun_contact;
	float sun_untinted_strength;
	int sun_soft;
