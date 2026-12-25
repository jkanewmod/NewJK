// newjk: frames kept, also over a map load, and drawn as pictures

#include "tr_local.h"

static struct {
	image_t			image;		// not in the image pool: it owns its memory
	VkDeviceMemory	memory;
	qboolean		wanted;		// for the queued RC_HOLDFRAME
	qboolean		valid;
	qboolean		recorded;	// in the frame that is not submitted yet
	qboolean		dropped;	// freed once the frame that may still draw it is submitted
} heldFrames[2];

static void vk_free_held_slot( int slot )
{
	auto *held = &heldFrames[slot];

	held->wanted = held->valid = held->dropped = qfalse;

	if ( held->image.handle == VK_NULL_HANDLE )
		return;

	vk_wait_idle();

	if ( held->image.descriptor_set != VK_NULL_HANDLE )
		qvkFreeDescriptorSets( vk.device, vk.descriptor_pool, 1, &held->image.descriptor_set );
	if ( held->image.view != VK_NULL_HANDLE )
		qvkDestroyImageView( vk.device, held->image.view, NULL );
	qvkDestroyImage( vk.device, held->image.handle, NULL );
	if ( held->memory != VK_NULL_HANDLE )
		VK_FREE_MEMORY( vk.device, held->memory );

	Com_Memset( held, 0, sizeof( *held ) );
}

void vk_free_held_frame( void )
{
	for ( int i = 0; i < (int)ARRAY_LEN( heldFrames ); i++ )
		vk_free_held_slot( i );
}

// the descriptor pool was reset
void vk_held_frame_descriptors_lost( void )
{
	for ( auto &held : heldFrames ) {
		held.image.descriptor_set = VK_NULL_HANDLE;
		held.wanted = qfalse;
	}
}

static qboolean vk_create_held_frame( int slot )
{
	auto *held = &heldFrames[slot];
	VkImageCreateInfo ci;
	VkImageViewCreateInfo vi;
	VkMemoryRequirements mr;
	VkMemoryAllocateInfo ai;

	if ( held->image.handle != VK_NULL_HANDLE ) {
		if ( held->image.uploadWidth == (uint32_t)glConfig.vidWidth && held->image.uploadHeight == (uint32_t)glConfig.vidHeight )
			return qtrue;
		return qfalse;
	}

	Com_Memset( &ci, 0, sizeof( ci ) );
	ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	ci.imageType = VK_IMAGE_TYPE_2D;
	ci.format = vk.color_format;
	ci.extent.width = glConfig.vidWidth;
	ci.extent.height = glConfig.vidHeight;
	ci.extent.depth = 1;
	ci.mipLevels = 1;
	ci.arrayLayers = 1;
	ci.samples = VK_SAMPLE_COUNT_1_BIT;
	ci.tiling = VK_IMAGE_TILING_OPTIMAL;
	ci.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if ( qvkCreateImage( vk.device, &ci, NULL, &held->image.handle ) != VK_SUCCESS ) {
		held->image.handle = VK_NULL_HANDLE;
		return qfalse;
	}

	qvkGetImageMemoryRequirements( vk.device, held->image.handle, &mr );
	Com_Memset( &ai, 0, sizeof( ai ) );
	ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	ai.allocationSize = mr.size;
	ai.memoryTypeIndex = vk_find_memory_type( mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT );
	if ( VK_ALLOCATE_MEMORY( vk.device, &ai, &held->memory, "held frame" ) != VK_SUCCESS ) {
		held->memory = VK_NULL_HANDLE;
		vk_free_held_slot( slot );
		return qfalse;
	}
	VK_CHECK( qvkBindImageMemory( vk.device, held->image.handle, held->memory, 0 ) );

	Com_Memset( &vi, 0, sizeof( vi ) );
	vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	vi.image = held->image.handle;
	vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
	vi.format = vk.color_format;
	vi.components.a = VK_COMPONENT_SWIZZLE_ONE;
	vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	vi.subresourceRange.levelCount = 1;
	vi.subresourceRange.layerCount = 1;
	if ( qvkCreateImageView( vk.device, &vi, NULL, &held->image.view ) != VK_SUCCESS ) {
		held->image.view = VK_NULL_HANDLE;
		vk_free_held_slot( slot );
		return qfalse;
	}

	held->image.imgName = (char *)"*heldFrame";
	held->image.uploadWidth = glConfig.vidWidth;
	held->image.uploadHeight = glConfig.vidHeight;
	held->image.wrapClampMode = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	return qtrue;
}

// between render passes: the color image holds the picture before gamma
void vk_record_held_frame( int slot )
{
	auto *held = &heldFrames[slot];
	VkCommandBuffer cb = vk.cmd->command_buffer;
	VkImageCopy region;

	if ( !held->wanted || !vk.fboActive )
		return;

	held->wanted = held->valid = qfalse;
	if ( !vk_create_held_frame( slot ) )
		return;

	vk_record_image_layout_transition( cb, vk.color_image, VK_IMAGE_ASPECT_COLOR_BIT,
		VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, 0 );
	vk_record_image_layout_transition( cb, held->image.handle, VK_IMAGE_ASPECT_COLOR_BIT,
		VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0 );

	Com_Memset( &region, 0, sizeof( region ) );
	region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	region.srcSubresource.layerCount = 1;
	region.dstSubresource = region.srcSubresource;
	region.extent.width = glConfig.vidWidth;
	region.extent.height = glConfig.vidHeight;
	region.extent.depth = 1;
	qvkCmdCopyImage( cb, vk.color_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		held->image.handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region );

	vk_record_image_layout_transition( cb, held->image.handle, VK_IMAGE_ASPECT_COLOR_BIT,
		VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, 0 );
	vk_record_image_layout_transition( cb, vk.color_image, VK_IMAGE_ASPECT_COLOR_BIT,
		VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, 0 );

	held->valid = held->recorded = qtrue;
}

void RE_HoldFrame( int slot, qboolean hold )
{
	auto *held = &heldFrames[slot];

	if ( !vk.active || vk.deviceLost )
		return;

	if ( hold ) {
		endFrameCommand_t *cmd = (endFrameCommand_t *)R_GetCommandBuffer( sizeof( *cmd ) );

		if ( cmd ) {
			cmd->commandId = RC_HOLDFRAME;
			cmd->buffer = slot;
			held->dropped = qfalse;
			held->wanted = qtrue;
		}
	}
	else {
		held->wanted = held->valid = qfalse;
		held->dropped = qtrue;
	}
}

void vk_held_frame_submitted( void )
{
	for ( int i = 0; i < (int)ARRAY_LEN( heldFrames ); i++ ) {
		heldFrames[i].recorded = qfalse;
		if ( heldFrames[i].dropped )
			vk_free_held_slot( i );
	}
}

// the frame is thrown away
void vk_held_frame_lost( void )
{
	for ( auto &held : heldFrames ) {
		if ( held.recorded )
			held.valid = held.recorded = qfalse;
	}
}

qboolean RE_DrawHeldFrame( int slot, float alpha )
{
	auto *held = &heldFrames[slot];
	const float white[4] = { 1, 1, 1, alpha };

	if ( !tr.registered || !vk.active || vk.deviceLost || !held->valid )
		return qfalse;

	// the mode changed under it
	if ( held->image.uploadWidth != (uint32_t)glConfig.vidWidth || held->image.uploadHeight != (uint32_t)glConfig.vidHeight )
		return qfalse;

	if ( held->image.descriptor_set == VK_NULL_HANDLE ) {
		vk_alloc_image_descriptor( &held->image );
		vk_update_descriptor_set( &held->image, qfalse );
	}

	tr.heldFrameShader[slot]->stages[0]->bundle[0].image[0] = &held->image;
	RE_SetColor( white );
	RE_StretchPic( 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, 0, 0, 1, 1, tr.heldFrameShader[slot]->index );
	RE_SetColor( NULL );
	return qtrue;
}
