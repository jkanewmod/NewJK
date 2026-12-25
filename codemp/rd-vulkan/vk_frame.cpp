/*
===========================================================================
Copyright (C) 1999 - 2005, Id Software, Inc.
Copyright (C) 2000 - 2013, Raven Software, Inc.
Copyright (C) 2001 - 2013, Activision, Inc.
Copyright (C) 2013 - 2015, OpenJK contributors

This file is part of the OpenJK source code.

OpenJK is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License version 2 as
published by the Free Software Foundation.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, see <http://www.gnu.org/licenses/>.
===========================================================================
*/

#include "tr_local.h"
#include "cgame/cg_capture.h"

void vk_create_sync_primitives( void )
{
    uint32_t i;
    VkFenceCreateInfo fence_desc;
    VkSemaphoreCreateInfo desc;

    desc.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    desc.pNext = NULL;
    desc.flags = 0;

#ifdef USE_UPLOAD_QUEUE
	VK_CHECK( qvkCreateSemaphore( vk.device, &desc, NULL, &vk.image_uploaded2 ) );
#endif

	// all commands submitted
    for ( i = 0; i < NUM_COMMAND_BUFFERS; i++ )
    {
        desc.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        desc.pNext = NULL;
        desc.flags = 0;

        // swapchain image acquired
        VK_CHECK( qvkCreateSemaphore( vk.device, &desc, NULL, &vk.tess[i].image_acquired ) );
#ifdef USE_UPLOAD_QUEUE
		// second semaphore to synchronize additional tasks (e.g. image upload)
		VK_CHECK( qvkCreateSemaphore( vk.device, &desc, NULL, &vk.tess[i].rendering_finished2 ) );
#endif
        fence_desc.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fence_desc.pNext = NULL;
		//fence_desc.flags = VK_FENCE_CREATE_SIGNALED_BIT; // so it can be used to start rendering
		fence_desc.flags = 0; // non-signalled state
        VK_CHECK( qvkCreateFence( vk.device, &fence_desc, NULL, &vk.tess[i].rendering_finished_fence ) );

        vk_debug("Created sync primitives \n");
		//vk.tess[i].waitForFence = qtrue;
        vk.tess[i].waitForFence = qfalse;

        VK_SET_OBJECT_NAME( vk.tess[i].image_acquired, va("image_acquired semaphore %i", i), VK_DEBUG_REPORT_OBJECT_TYPE_SEMAPHORE_EXT );  
#ifdef USE_UPLOAD_QUEUE
		VK_SET_OBJECT_NAME( vk.tess[i].rendering_finished2, va( "rendering_finished2 semaphore %i", i ), VK_DEBUG_REPORT_OBJECT_TYPE_SEMAPHORE_EXT );
#endif
        VK_SET_OBJECT_NAME( vk.tess[i].rendering_finished_fence, "rendering_finished fence", VK_DEBUG_REPORT_OBJECT_TYPE_FENCE_EXT );
    }

	fence_desc.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	fence_desc.pNext = NULL;
	fence_desc.flags = 0;

#ifdef USE_UPLOAD_QUEUE
	VK_CHECK( qvkCreateFence( vk.device, &fence_desc, NULL, &vk.aux_fence ) );
	VK_SET_OBJECT_NAME( vk.aux_fence, "aux fence", VK_DEBUG_REPORT_OBJECT_TYPE_FENCE_EXT );

	vk.rendering_finished = VK_NULL_HANDLE;
	vk.image_uploaded = VK_NULL_HANDLE;
	vk.aux_fence_wait = qfalse;
#endif
}

void vk_destroy_sync_primitives( void )
{
    uint32_t i;

    vk_debug("Destroy Sempahore and Fence\n");

#ifdef USE_UPLOAD_QUEUE
	qvkDestroySemaphore( vk.device, vk.image_uploaded2, NULL );
#endif

    for (i = 0; i < NUM_COMMAND_BUFFERS; i++) {
        qvkDestroySemaphore(vk.device, vk.tess[i].image_acquired, NULL);
#ifdef USE_UPLOAD_QUEUE
		qvkDestroySemaphore( vk.device, vk.tess[i].rendering_finished2, NULL );
#endif
        qvkDestroyFence(vk.device, vk.tess[i].rendering_finished_fence, NULL);
        vk.tess[i].waitForFence = qfalse;
        vk.tess[i].swapchain_image_acquired = qfalse;
    }

#ifdef USE_UPLOAD_QUEUE
	qvkDestroyFence( vk.device, vk.aux_fence, NULL );

	vk.rendering_finished = VK_NULL_HANDLE;
	vk.image_uploaded = VK_NULL_HANDLE;
#endif
}

void vk_create_framebuffers()
{
    vk_debug("Create vk.framebuffers \n");

    VkImageView attachments[3];
    VkFramebufferCreateInfo desc;
    uint32_t i;
    
    desc.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    desc.pNext = NULL;
    desc.flags = 0;
    desc.pAttachments = attachments;
    desc.layers = 1;
    
    for (i = 0; i < vk.swapchain_image_count; i++)
    {
        desc.renderPass = vk.render_pass.main.handle;
        desc.attachmentCount = 2;

        if (r_fbo->integer == 0) {
            desc.width = gls.windowWidth;
            desc.height = gls.windowHeight;
            attachments[0] = vk.swapchain_image_views[i];
            attachments[1] = vk.depth_image_view;

            if (vk.msaaActive) {
                desc.attachmentCount = 3;
                attachments[2] = vk.msaa_image_view;
            }

            VK_CHECK(qvkCreateFramebuffer(vk.device, &desc, NULL, &vk.framebuffers.main[i]));
            VK_SET_OBJECT_NAME(vk.framebuffers.main[i], "framebuffer - main", VK_DEBUG_REPORT_OBJECT_TYPE_FRAMEBUFFER_EXT);
        }
        else {
            if (i == 0) {
                desc.width = glConfig.vidWidth;
                desc.height = glConfig.vidHeight;
                attachments[0] = vk.color_image_view;
                attachments[1] = vk.depth_image_view;

                if (vk.msaaActive) {
                    desc.attachmentCount = 3;
                    attachments[2] = vk.msaa_image_view;
                }

                VK_CHECK(qvkCreateFramebuffer(vk.device, &desc, NULL, &vk.framebuffers.main[i]));
                VK_SET_OBJECT_NAME(vk.framebuffers.main[i], "framebuffer - main", VK_DEBUG_REPORT_OBJECT_TYPE_FRAMEBUFFER_EXT);
            }
            else {
                vk.framebuffers.main[i] = vk.framebuffers.main[0];
            }

            // gamma correction
            desc.renderPass = vk.render_pass.gamma.handle;
            desc.attachmentCount = 1;
            desc.width = gls.windowWidth;
            desc.height = gls.windowHeight;
            attachments[0] = vk.swapchain_image_views[i];
            VK_CHECK(qvkCreateFramebuffer(vk.device, &desc, NULL, &vk.framebuffers.gamma[i]));
            VK_SET_OBJECT_NAME(vk.framebuffers.gamma[i], "framebuffer - gamma-correction", VK_DEBUG_REPORT_OBJECT_TYPE_FRAMEBUFFER_EXT);
        }
    }

    vk_debug("Created vk.framebuffers with fbo off\n");

    if (vk.fboActive)
    {
        // screenmap
        desc.renderPass = vk.render_pass.screenmap.handle;
        desc.attachmentCount = 2;
        desc.width = vk.screenMapWidth;
        desc.height = vk.screenMapHeight;

        // set color and depth attachment
        attachments[0] = vk.screenMap.color_image_view;
        attachments[1] = vk.screenMap.depth_image_view;

        if ((VkSampleCountFlagBits)vk.screenMapSamples > VK_SAMPLE_COUNT_1_BIT)
        {
            desc.attachmentCount = 3;
            attachments[2] = vk.screenMap.color_image_view_msaa;
        }

        VK_CHECK(qvkCreateFramebuffer(vk.device, &desc, NULL, &vk.framebuffers.screenmap));
        VK_SET_OBJECT_NAME(vk.framebuffers.screenmap, "framebuffer - screenmap", VK_DEBUG_REPORT_OBJECT_TYPE_FRAMEBUFFER_EXT);

        if ( vk.capture.image != VK_NULL_HANDLE )
        {
            attachments[0] = vk.capture.image_view;

            desc.renderPass = vk.render_pass.capture.handle;
            desc.pAttachments = attachments;
            desc.attachmentCount = 1;
            desc.width = gls.captureWidth;
            desc.height = gls.captureHeight;

            VK_CHECK(qvkCreateFramebuffer(vk.device, &desc, NULL, &vk.framebuffers.capture));
            VK_SET_OBJECT_NAME(vk.framebuffers.capture, "framebuffer - capture", VK_DEBUG_REPORT_OBJECT_TYPE_FRAMEBUFFER_EXT);
        }

        if( vk.dglowActive )
        {
            uint32_t width = gls.captureWidth;
            uint32_t height = gls.captureHeight;

            desc.renderPass = vk.render_pass.dglow.extract.handle;
            desc.width = width;
            desc.height = height;

            desc.attachmentCount = 2;
            attachments[0] = vk.dglow_image_view[0];
            attachments[1] = vk.depth_image_view;

            if ( vk.msaaActive ) {
                desc.attachmentCount = 3;
                attachments[2] = vk.dglow_msaa_image_view;
            }

            VK_CHECK( qvkCreateFramebuffer( vk.device, &desc, NULL, &vk.framebuffers.dglow.extract ) );
            VK_SET_OBJECT_NAME( vk.framebuffers.dglow.extract, "framebuffer - dglow extract", VK_DEBUG_REPORT_OBJECT_TYPE_FRAMEBUFFER_EXT );

            for ( i = 0; i < ARRAY_LEN( vk.framebuffers.dglow.blur ); i += 2 )
            {
                width /= 2;
                height /= 2;

                desc.renderPass = vk.render_pass.dglow.blur[i].handle;
                desc.width = width;
                desc.height = height;    
                desc.attachmentCount = 1;

                attachments[0] = vk.dglow_image_view[i + 0 + 1];
                VK_CHECK( qvkCreateFramebuffer( vk.device, &desc, NULL, &vk.framebuffers.dglow.blur[i + 0] ) );

                attachments[0] = vk.dglow_image_view[i + 1 + 1];
                VK_CHECK( qvkCreateFramebuffer( vk.device, &desc, NULL, &vk.framebuffers.dglow.blur[i + 1] ) );

                VK_SET_OBJECT_NAME( vk.framebuffers.dglow.blur[i + 0], va( "framebuffer - dglow blur %i", i + 0 ), VK_DEBUG_REPORT_OBJECT_TYPE_FRAMEBUFFER_EXT );
                VK_SET_OBJECT_NAME( vk.framebuffers.dglow.blur[i + 1], va( "framebuffer - dglow blur %i", i + 1 ), VK_DEBUG_REPORT_OBJECT_TYPE_FRAMEBUFFER_EXT );
            }
        }

        if ( vk.bloomActive )
        {
            uint32_t width = gls.captureWidth;
            uint32_t height = gls.captureHeight;

            // bloom color extraction
            desc.renderPass = vk.render_pass.bloom.extract.handle;
            desc.width = width;
            desc.height = height;

            desc.attachmentCount = 1;
            attachments[0] = vk.bloom_image_view[0];

            VK_CHECK( qvkCreateFramebuffer( vk.device, &desc, NULL, &vk.framebuffers.bloom.extract ) );

            VK_SET_OBJECT_NAME( vk.framebuffers.bloom.extract, "framebuffer - bloom extraction", VK_DEBUG_REPORT_OBJECT_TYPE_FRAMEBUFFER_EXT );

            for ( i = 0; i < ARRAY_LEN(vk.framebuffers.bloom.blur); i += 2 )
            {
                width /= 2;
                height /= 2;

                desc.renderPass = vk.render_pass.bloom.blur[i].handle;
                desc.width = width;
                desc.height = height;    
                desc.attachmentCount = 1;

                attachments[0] = vk.bloom_image_view[i + 0 + 1];
                VK_CHECK( qvkCreateFramebuffer( vk.device, &desc, NULL, &vk.framebuffers.bloom.blur[i + 0] ) );

                attachments[0] = vk.bloom_image_view[i + 1 + 1];
                VK_CHECK( qvkCreateFramebuffer( vk.device, &desc, NULL, &vk.framebuffers.bloom.blur[i + 1] ) );

                VK_SET_OBJECT_NAME( vk.framebuffers.bloom.blur[i + 0], va( "framebuffer - bloom blur %i", i + 0 ), VK_DEBUG_REPORT_OBJECT_TYPE_FRAMEBUFFER_EXT );
                VK_SET_OBJECT_NAME( vk.framebuffers.bloom.blur[i + 1], va( "framebuffer - bloom blur %i", i + 1 ), VK_DEBUG_REPORT_OBJECT_TYPE_FRAMEBUFFER_EXT );
            }
        }

        vk_debug("Created vk.framebuffers with fbo on\n");
    }

    
}

static void vk_destroy_framebuffer( VkFramebuffer *framebuffer )
{
    if ( framebuffer && *framebuffer != VK_NULL_HANDLE ) {
        qvkDestroyFramebuffer( vk.device, *framebuffer, NULL );
        *framebuffer = VK_NULL_HANDLE;
    }
}

void vk_destroy_framebuffers( void )
{
    uint32_t i;

    vk_debug("Destroy vk.framebuffers\n");

    for ( i = 0; i < vk.swapchain_image_count; i++ ) {
        if ( vk.framebuffers.main[i] != VK_NULL_HANDLE ) {
            if ( !vk.fboActive || i == 0 )
                vk_destroy_framebuffer( &vk.framebuffers.main[i] );
            else
                vk.framebuffers.main[i] = VK_NULL_HANDLE;
        }

        vk_destroy_framebuffer( &vk.framebuffers.gamma[i] );
    }

    vk_destroy_framebuffer( &vk.framebuffers.screenmap );
    vk_destroy_framebuffer( &vk.framebuffers.capture );
    vk_destroy_framebuffer( &vk.framebuffers.bloom.extract );
    vk_destroy_framebuffer( &vk.framebuffers.dglow.extract );

    for ( i = 0; i < ARRAY_LEN( vk.framebuffers.bloom.blur ); i++ )
        vk_destroy_framebuffer( &vk.framebuffers.bloom.blur[i] );

    for ( i = 0; i < ARRAY_LEN( vk.framebuffers.dglow.blur ); i++ )
        vk_destroy_framebuffer( &vk.framebuffers.dglow.blur[i] );
}

static qboolean vk_find_screenmap_drawsurfs( void )
{
    const void* curCmd = &backEndData->commands.cmds;
    const drawBufferCommand_t* db_cmd;
    const drawSurfsCommand_t* ds_cmd;

    for (;; ) {
        curCmd = PADP(curCmd, sizeof(void*));
        switch (*(const int*)curCmd) {
        case RC_DRAW_BUFFER:
            db_cmd = (const drawBufferCommand_t*)curCmd;
            curCmd = (const void*)(db_cmd + 1);
            break;
        case RC_DRAW_SURFS:
            ds_cmd = (const drawSurfsCommand_t*)curCmd;
            return ds_cmd->refdef.needScreenMap;
        default:
            return qfalse;
        }
    }
}

/*
==================
vk_set_device_lost

Records that the Vulkan device has been lost. A lost device never recovers on its own - every
subsequent Vulkan call returns VK_ERROR_DEVICE_LOST as well - so all we can do is stop submitting
work and leave it to the client to shut the game down (RE_DeviceLost -> CL_Frame).

Erroring out from here instead would unwind through state the current render call is still walking,
so setting the flag is all this does. Do not be tempted to "just retry": that is what produced
silent multi-minute freezes.

This print is the only record of which Vulkan call noticed - the client's error message names the
device but not the call - and it reaches the crash log written on the way out. Keep it informative.
==================
*/
void vk_set_device_lost( const char *funcname )
{
	// newjk: stop submitting the moment the device is gone
	if ( vk.deviceLost )
		return;	// already reported, don't spam the log with one line per attempted frame

	vk.deviceLost = qtrue;

	ri.Printf( PRINT_ALL, S_COLOR_RED "********************\n"
		"The GPU stopped responding (device lost, reported by %s).\n"
		"Rendering has been halted.\n"
		"********************\n", funcname );
}

/*
	newjk: whether this frame skips acquire, the gamma pass to the swapchain, the present semaphores and
	the present itself. The frame still renders and submits into the offscreen targets, so grabs and
	screenshots work. Without fbo the swapchain image is the main target, so only minimizing skips.
*/
static qboolean vk_skip_present( void )
{
	return (qboolean)( ri.VK_IsMinimized() || ( vk.presentSuppressed && vk.fboActive ) );
}

void RE_SetPresent( qboolean present )
{
	vk.presentSuppressed = (qboolean)!present;
}

void vk_begin_frame( void )
{
	VkCommandBufferBeginInfo begin_info;
	VkResult res;

	// newjk: stop submitting the moment the device is gone
	if ( vk.deviceLost )
		return;

	if ( vk.frame_count++ ) // might happen during stereo rendering
		return;

	R_ImagesFrameSweep();

#ifdef USE_UPLOAD_QUEUE
	vk_flush_staging_buffer( qtrue );
#else
	vk_flush_upload_batch();
#endif

	vk.cmd = &vk.tess[ vk.cmd_index ];

	if ( vk.cmd->waitForFence ) {
		vk.cmd->waitForFence = qfalse;
		res = qvkWaitForFences( vk.device, 1, &vk.cmd->rendering_finished_fence, VK_FALSE, 1e10 );
		if ( res != VK_SUCCESS ) {
			if ( res == VK_ERROR_DEVICE_LOST ) {
				// The device is gone for good - retrying here would spin forever, because every
				// call from now on returns the same error. Flag it and stop; the client polls
				// RE_DeviceLost() and errors out from a safe point outside this stack.
				vk_set_device_lost( "vkWaitForFences" );
				return;
			}
			else {
				ri.Error( ERR_FATAL, "Vulkan: %s returned %s", "vkWaitForFences", vk_result_string( res ) );
			}
		}
		VK_CHECK( qvkResetFences( vk.device, 1, &vk.cmd->rendering_finished_fence ) );
		if ( vk.cmd->serial > vk.completedSerial )
			vk.completedSerial = vk.cmd->serial;
    }

	if ( !vk_skip_present() && !vk.cmd->swapchain_image_acquired ) {
		qboolean retry = qfalse;
_retry:
        res = qvkAcquireNextImageKHR( vk.device, vk.swapchain, 5 * 1000000000ULL, vk.cmd->image_acquired, VK_NULL_HANDLE, &vk.cmd->swapchain_image_index );
		// when running via RDP: "Application has already acquired the maximum number of images (0x2)"
		// probably caused by "device lost" errors
		if ( res < 0 ) {
			if ( res == VK_ERROR_OUT_OF_DATE_KHR && retry == qfalse ) {
				// swapchain re-creation needed
				retry = qtrue;
				vk_restart_swapchain( __func__ );
				goto _retry;
			} else if ( res == VK_ERROR_DEVICE_LOST ) {
				// flag it rather than ri.Error-ing from inside the frame, so the client reports it
				// from between frames like every other device loss
				vk_set_device_lost( "vkAcquireNextImageKHR" );
				return;
			} else {
				ri.Error( ERR_FATAL, "vkAcquireNextImageKHR returned %s", vk_result_string( res ) );
			}
		}
        vk.cmd->swapchain_image_acquired = qtrue;
	}
    
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin_info.pNext = VK_NULL_HANDLE;
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    begin_info.pInheritanceInfo = VK_NULL_HANDLE;

    VK_CHECK( qvkBeginCommandBuffer( vk.cmd->command_buffer, &begin_info ) );

	if ( !vk_skip_present() && vk.swapchain_images_inited[ vk.cmd->swapchain_image_index ] == qfalse ) {
		// perform initial swapchain image layout transition
		vk.swapchain_images_inited[ vk.cmd->swapchain_image_index ] = qtrue;
		vk_record_image_layout_transition( vk.cmd->command_buffer, vk.swapchain_images[ vk.cmd->swapchain_image_index ],
			VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, vk.initSwapchainLayout,
			VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0 );
	}

	// Ensure visibility of geometry buffers writes.
	//record_buffer_memory_barrier( vk.cmd->command_buffer, vk.cmd->vertex_buffer, vk.geometry_buffer_size, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, VK_ACCESS_HOST_WRITE_BIT, VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT );

#if 0
	// add explicit layout transition dependency
	if ( vk.fboActive ) {
		record_image_layout_transition( vk.cmd->command_buffer, vk.color_image, VK_IMAGE_ASPECT_COLOR_BIT,
			VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, 0 );
	} else {
		record_image_layout_transition( vk.cmd->command_buffer, vk.swapchain_images[ vk.swapchain_image_index ], VK_IMAGE_ASPECT_COLOR_BIT,
			VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, 0, 0 );
	}
#endif

#ifdef USE_VK_STATS
    if (vk.cmd->vertex_buffer_offset > vk.stats.vertex_buffer_max) {
        vk.stats.vertex_buffer_max = vk.cmd->vertex_buffer_offset;
    }

    if (vk.stats.push_size > vk.stats.push_size_max) {
        vk.stats.push_size_max = vk.stats.push_size;
    }
#endif

    vk.cmd->last_pipeline = VK_NULL_HANDLE;

    backEnd.screenMapDone = qfalse;

    if (vk_find_screenmap_drawsurfs()) {
        vk_begin_screenmap_render_pass();
    }
    else {
        vk_begin_main_render_pass();
    }

	// dynamic vertex buffer layout
    vk.cmd->vertex_buffer_offset = 0;
    vk.cmd->indirect_buffer_offset = 0;
    Com_Memset( vk.cmd->buf_offset, 0, sizeof( vk.cmd->buf_offset ) );
    Com_Memset( vk.cmd->vbo_offset, 0, sizeof( vk.cmd->vbo_offset ) );
    vk.cmd->curr_index_buffer = VK_NULL_HANDLE;
    vk.cmd->curr_index_offset = 0;
    vk.cmd->num_indexes = 0;

    Com_Memset(&vk.cmd->descriptor_set, 0, sizeof(vk.cmd->descriptor_set));
    vk.cmd->descriptor_set.start = ~0U;
    //vk.cmd->descriptor_set.end = 0;

    Com_Memset(&vk.cmd->scissor_rect, 0, sizeof(vk.cmd->scissor_rect));

#ifdef USE_VK_STATS
    // other stats
    vk.stats.push_size = 0;
#endif
}

void vk_release_indirect_buffers( void )
{
    uint32_t i;

    for (i = 0; i < NUM_COMMAND_BUFFERS; i++) {
        VK_DESTROY_BUFFER(vk.device, vk.tess[i].indirect_buffer);
        vk.tess[i].indirect_buffer = VK_NULL_HANDLE;
    }

    VK_FREE_MEMORY(vk.device, vk.indirect_buffer_memory);
    vk.indirect_buffer_memory = VK_NULL_HANDLE;
}

void vk_release_geometry_buffers( void )
{
    uint32_t i;

    for (i = 0; i < NUM_COMMAND_BUFFERS; i++) {
        VK_DESTROY_BUFFER(vk.device, vk.tess[i].vertex_buffer);
        vk.tess[i].vertex_buffer = VK_NULL_HANDLE;
    }

    VK_FREE_MEMORY(vk.device, vk.geometry_buffer_memory);
    vk.geometry_buffer_memory = VK_NULL_HANDLE;
}

static void vk_resize_geometry_buffer( void )
{
    uint32_t i;

    vk_end_render_pass();

    VK_CHECK(qvkEndCommandBuffer(vk.cmd->command_buffer));
    
    //VK_CHECK(qvkResetCommandBuffer(vk.cmd->command_buffer, (VkCommandBufferResetFlagBits)1));
    //VK_CHECK(qvkResetCommandBuffer(vk.cmd->command_buffer, 0);

    vk_wait_idle();

    vk_release_geometry_buffers();

    vk_create_vertex_buffer(vk.geometry_buffer_size_new);

    for (i = 0; i < NUM_COMMAND_BUFFERS; i++)
        vk_update_uniform_descriptor(vk.tess[i].uniform_descriptor, vk.tess[i].vertex_buffer);

    ri.Printf(PRINT_DEVELOPER, "...geometry buffer resized to %iK\n", (int)(vk.geometry_buffer_size / 1024));
}

void vk_wait_idle( void )
{
    VK_CHECK(qvkDeviceWaitIdle(vk.device));
}

void vk_queue_wait_idle( void )
{
	VK_CHECK( qvkQueueWaitIdle( vk.queue ) );
}

void vk_free_image_chunks( void ) {
    int i;

    for (i = 0; i < vk_world.num_image_chunks; i++)
        if (vk_world.image_chunks[i].memory != VK_NULL_HANDLE)
            VK_FREE_MEMORY(vk.device, vk_world.image_chunks[i].memory);
    vk_world.num_image_chunks = 0;
    vk_reset_image_memory();
}

void vk_release_resources( qboolean keepImages ) {
    uint32_t i, j;
    static ImageChunk_t keptChunks[MAX_IMAGE_CHUNKS];
    int numKeptChunks = 0;

    vk_wait_idle();

    if ( keepImages ) {
        numKeptChunks = vk_world.num_image_chunks;
        Com_Memcpy( keptChunks, vk_world.image_chunks, sizeof( keptChunks[0] ) * numKeptChunks );
    } else {
        for (i = 0; i < vk_world.num_image_chunks; i++)
            if (vk_world.image_chunks[i].memory != VK_NULL_HANDLE)
                VK_FREE_MEMORY(vk.device, vk_world.image_chunks[i].memory);
        vk_reset_image_memory();
    }

    vk_clean_staging_buffer();

    if (vk.staging_buffer.handle != VK_NULL_HANDLE)
        VK_DESTROY_BUFFER(vk.device, vk.staging_buffer.handle);

    if (vk.staging_buffer.memory != VK_NULL_HANDLE)
        VK_FREE_MEMORY(vk.device, vk.staging_buffer.memory);

#ifdef USE_VBO_SS
    vk_clean_surface_sprites();
#endif
#ifdef USE_VBO
	vk_release_world_vbo();
	vk_release_model_vbo();
#endif
    // vk_destroy_samplers();

    for (i = vk.pipelines_world_base; i < vk.pipelines_count; i++) {
        for (j = 0; j < RENDER_PASS_COUNT; j++) {
            if (vk.pipelines[i].handle[j] != VK_NULL_HANDLE) {
                qvkDestroyPipeline(vk.device, vk.pipelines[i].handle[j], NULL);
                vk.pipelines[i].handle[j] = VK_NULL_HANDLE;
                vk.pipeline_create_count--;
            }
        }
        Com_Memset(&vk.pipelines[i], 0, sizeof(vk.pipelines[0]));
    }
    vk.pipelines_count = vk.pipelines_world_base;

    VK_CHECK(qvkResetDescriptorPool(vk.device, vk.descriptor_pool, 0));
    vk_held_frame_descriptors_lost();

    if (vk_world.num_image_chunks > 1) {
        // if we allocated more than 2 image chunks - use doubled default size
        vk.image_chunk_size = (IMAGE_CHUNK_SIZE * 2);
    }
#if 0 // do not reduce chunk size
    else if (vk_world.num_image_chunks == 1) {
        // otherwise set to default if used less than a half
        if (vk_world.image_chunks[0].used < (IMAGE_CHUNK_SIZE - (IMAGE_CHUNK_SIZE / 10))) {
            vk.image_chunk_size = IMAGE_CHUNK_SIZE;
        }
    }
#endif

    Com_Memset(&vk_world, 0, sizeof(vk_world));

    if ( numKeptChunks ) {
        vk_world.num_image_chunks = numKeptChunks;
        Com_Memcpy( vk_world.image_chunks, keptChunks, sizeof( keptChunks[0] ) * numKeptChunks );
    }

    // Reset geometry buffers offsets
    for (i = 0; i < NUM_COMMAND_BUFFERS; i++) {
        vk.tess[i].vertex_buffer_offset = 0;
        vk.tess[i].indirect_buffer_offset = 0;
    }

    Com_Memset(vk.cmd->buf_offset, 0, sizeof(vk.cmd->buf_offset));
    Com_Memset(vk.cmd->vbo_offset, 0, sizeof(vk.cmd->vbo_offset));

    Com_Memset( &vk.stats, 0, sizeof( vk.stats ) );
}

void vk_end_frame( void )
{
	// newjk: stop submitting the moment the device is gone
	if ( vk.deviceLost )
		return;

 #ifdef USE_UPLOAD_QUEUE
	VkSemaphore waits[2], signals[2];
	const VkPipelineStageFlags wait_dst_stage_mask[2] = {VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT};
#else
	const VkPipelineStageFlags wait_dst_stage_mask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
#endif
    VkSubmitInfo submit_info;


    if ( vk.frame_count == 0 )
        return;

    vk.frame_count = 0;
    tr.ss.groups_count = 0;

    if ( vk.geometry_buffer_size_new )
    {
        vk_resize_geometry_buffer();
        vk_held_frame_lost();
		// issue: one frame may be lost during video recording
		// solution: re-record all commands again? (might be complicated though)
        return;
    }

    if ( vk.fboActive ) {
        {
            vk.cmd->last_pipeline = VK_NULL_HANDLE; // do not restore clobbered descriptors in vk_bloom()

            if ( vk.bloomActive )
                vk_bloom();

            if ( backEnd.screenshotMask && vk.capture.image )
            {
                vk_end_render_pass();

                // render to capture FBO
                vk_begin_render_pass(vk.render_pass.capture.handle, vk.framebuffers.capture, qfalse, gls.captureWidth, gls.captureHeight);
                qvkCmdBindPipeline(vk.cmd->command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.capture_pipeline);
                qvkCmdBindDescriptorSets(vk.cmd->command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.pipeline_layout_post_process, 0, 1, &vk.color_descriptor, 0, NULL);

                qvkCmdDraw(vk.cmd->command_buffer, 4, 1, 0, 0);
            }

            if ( !vk_skip_present() ) {
                vk_end_render_pass();

                vk.renderWidth = gls.windowWidth;
                vk.renderHeight = gls.windowHeight;
                vk.renderScaleX = vk.renderScaleY = 1.0;

                vk_begin_render_pass( vk.render_pass.gamma.handle, vk.framebuffers.gamma[vk.cmd->swapchain_image_index], qfalse, vk.renderWidth, vk.renderHeight );

                // newjk: r_blackBars, the gamma pass only covers the fit rect
                if ( window.blackBars ) {
                    VkClearAttachment attachment;
                    VkClearRect rect;

                    Com_Memset( &attachment, 0, sizeof( attachment ) );
                    attachment.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                    attachment.colorAttachment = 0;
                    attachment.clearValue.color.float32[3] = 1.0f;

                    Com_Memset( &rect, 0, sizeof( rect ) );
                    rect.rect.extent.width = gls.windowWidth;
                    rect.rect.extent.height = gls.windowHeight;
                    rect.layerCount = 1;

                    qvkCmdClearAttachments( vk.cmd->command_buffer, 1, &attachment, 1, &rect );
                }
                qvkCmdBindPipeline( vk.cmd->command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.gamma_pipeline );
                //qvkCmdBindDescriptorSets( vk.cmd->command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.pipeline_layout_post_process, 0, 1, &vk.dglow_image_descriptor[0], 0, NULL );
                qvkCmdBindDescriptorSets( vk.cmd->command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.pipeline_layout_post_process, 0, 1, &vk.color_descriptor, 0, NULL );

                qvkCmdDraw( vk.cmd->command_buffer, 4, 1, 0, 0 );
            }
        }
    }

    vk_end_render_pass();

    VK_CHECK( qvkEndCommandBuffer( vk.cmd->command_buffer ) );
 
    // Queue submission and synchronization 
    submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit_info.pNext = NULL;
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &vk.cmd->command_buffer;

    if ( !vk_skip_present() ) {
#ifdef USE_UPLOAD_QUEUE
		if ( vk.image_uploaded != VK_NULL_HANDLE ) {
			waits[0] = vk.cmd->image_acquired;
			waits[1] = vk.image_uploaded;
			submit_info.waitSemaphoreCount = 2;
			submit_info.pWaitSemaphores = &waits[0];
			submit_info.pWaitDstStageMask = &wait_dst_stage_mask[0];
			signals[0] = vk.swapchain_rendering_finished[ vk.cmd->swapchain_image_index ];
			signals[1] = vk.cmd->rendering_finished2;
			submit_info.signalSemaphoreCount = 2;
			submit_info.pSignalSemaphores = &signals[0];

			vk.rendering_finished = vk.cmd->rendering_finished2;
			vk.image_uploaded = VK_NULL_HANDLE;
		} else if ( vk.rendering_finished != VK_NULL_HANDLE ) {
			waits[0] = vk.cmd->image_acquired;
			waits[1] = vk.rendering_finished;
			submit_info.waitSemaphoreCount = 2;
			submit_info.pWaitSemaphores = &waits[0];
			submit_info.pWaitDstStageMask = &wait_dst_stage_mask[0];
			signals[0] = vk.swapchain_rendering_finished[ vk.cmd->swapchain_image_index ];
			signals[1] = vk.cmd->rendering_finished2;
			submit_info.signalSemaphoreCount = 2;
			submit_info.pSignalSemaphores = &signals[0];

			vk.rendering_finished = vk.cmd->rendering_finished2;
		} else {
			submit_info.waitSemaphoreCount = 1;
			submit_info.pWaitSemaphores = &vk.cmd->image_acquired;
			submit_info.pWaitDstStageMask = &wait_dst_stage_mask[0];
			submit_info.signalSemaphoreCount = 1;
			submit_info.pSignalSemaphores = &vk.swapchain_rendering_finished[ vk.cmd->swapchain_image_index ];
		}
#else
		submit_info.waitSemaphoreCount = 1;
		submit_info.pWaitSemaphores = &vk.cmd->image_acquired;
		submit_info.pWaitDstStageMask = &wait_dst_stage_mask;
		submit_info.signalSemaphoreCount = 1;
		submit_info.pSignalSemaphores = &vk.swapchain_rendering_finished[ vk.cmd->swapchain_image_index ];
#endif
    }
    else {
        submit_info.waitSemaphoreCount = 0;
        submit_info.pWaitSemaphores = NULL;
        submit_info.pWaitDstStageMask = NULL;
        submit_info.signalSemaphoreCount = 0;
        submit_info.pSignalSemaphores = NULL;
    }

    {
        // not VK_CHECK: that only writes to the debug log and carries on, and a GPU fault usually
        // surfaces here first - submitting into a dead device forever is exactly the silent freeze
        // this whole path exists to prevent
        VkResult submitRes = qvkQueueSubmit( vk.queue, 1, &submit_info, vk.cmd->rendering_finished_fence );

        if ( submitRes == VK_ERROR_DEVICE_LOST ) {
            vk_set_device_lost( "vkQueueSubmit" );
            return;
        }

        if ( submitRes < 0 )
            vk_debug( "Vulkan: error %s returned by qvkQueueSubmit \n", vk_result_string( submitRes ) );
    }

    vk.cmd->waitForFence = qtrue;

    // newjk: grabs recorded into this buffer complete with this submit
    vk.cmd->serial = ++vk.frameSerial;
    {
        uint32_t i;

        for ( i = 0; i < VK_CAPTURE_RING; i++ ) {
            if ( vk.captureRing[i].state == CAPSLOT_RECORDED && vk.captureRing[i].cmdIndex == vk.cmd_index ) {
                vk.captureRing[i].state = CAPSLOT_SUBMITTED;
                vk.captureRing[i].serial = vk.frameSerial;
            }
        }
    }

    // presentation may take undefined time to complete, we can't measure it in a reliable way
    backEnd.pc.msec = ri.Milliseconds() - backEnd.pc.msec;

    vk.renderPassIndex = RENDER_PASS_MAIN;
}

void vk_present_frame( void )
{
	VkPresentInfoKHR present_info;
	VkResult res;

	// newjk: stop submitting the moment the device is gone
	if ( vk.deviceLost )
		return;

	if ( vk_skip_present() || !vk.cmd->swapchain_image_acquired ) {
		vk.presentSuppressed = qfalse;
		// newjk: a submitted frame still moves on to the next command buffer, or every frame waits
		// on the previous one's fence
		if ( vk.cmd->waitForFence ) {
			vk.cmd_index++;
			vk.cmd_index %= NUM_COMMAND_BUFFERS;
			vk.cmd = &vk.tess[ vk.cmd_index ];
		}
		return;
	}

	vk.presentSuppressed = qfalse;

	if ( !vk.cmd->waitForFence ) {
		// nothing has been submitted this frame due to geometry buffer overflow?
		return;
	}

	present_info.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
	present_info.pNext = NULL;
	present_info.waitSemaphoreCount = 1;
	present_info.pWaitSemaphores = &vk.swapchain_rendering_finished[ vk.cmd->swapchain_image_index ];
	present_info.swapchainCount = 1;
	present_info.pSwapchains = &vk.swapchain;
	present_info.pImageIndices = &vk.cmd->swapchain_image_index;
	present_info.pResults = NULL;

    vk.cmd->swapchain_image_acquired = qfalse;

	res = qvkQueuePresentKHR( vk.queue, &present_info );
	switch ( res ) {
		case VK_SUCCESS:
			break;
		case VK_SUBOPTIMAL_KHR: {
			// newjk: the frame was still presented. Only rebuild if the window size actually changed;
			// some drivers report suboptimal on every present for reasons a rebuild can't fix, and
			// rebuilding anyway restarts the swapchain every frame (black screen). The size query
			// is a round trip to the display server, so it is asked a few times a second at most
			static int lastSizeCheck;
			int now = ri.Milliseconds();

			if ( now - lastSizeCheck >= 250 || now < lastSizeCheck ) {
				lastSizeCheck = now;
				if ( vk_surface_size_changed() )
					vk_restart_swapchain( __func__ );
			}
			break;
		}
		case VK_ERROR_OUT_OF_DATE_KHR:
			// swapchain re-creation needed
			vk_restart_swapchain( __func__ );
			break;
		case VK_ERROR_DEVICE_LOST:
			// previously logged at PRINT_DEVELOPER and ignored, which made this invisible at
			// default verbosity while the renderer spun on a dead device
			vk_set_device_lost( "vkQueuePresentKHR" );
			return;
		default:
			// or we don't
			ri.Error( ERR_FATAL, "vkQueuePresentKHR returned %s", vk_result_string( res ) );
	}

	// pickup next command buffer for rendering
	vk.cmd_index++;
	vk.cmd_index %= NUM_COMMAND_BUFFERS;
	vk.cmd = &vk.tess[ vk.cmd_index ];
}

static qboolean is_bgr( VkFormat format ) {
    switch (format) {
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_SNORM:
    case VK_FORMAT_B8G8R8A8_UINT:
    case VK_FORMAT_B8G8R8A8_SINT:
    case VK_FORMAT_B8G8R8A8_SRGB:
    case VK_FORMAT_B4G4R4A4_UNORM_PACK16:
        return qtrue;
    default:
        return qfalse;
    }
}

// newjk: CAPTURE_PIXFMT_RGBA32/BGRA32 for an 8-bit capture image, 0 when grabs cannot be read as 4 bytes a pixel
int vk_capture_native_format( void )
{
    switch ( vk.capture_format ) {
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SRGB:
        return CAPTURE_PIXFMT_RGBA32;
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_SRGB:
        return CAPTURE_PIXFMT_BGRA32;
    default:
        return 0;
    }
}

static void vk_capture_destroy_slot_buffer( int slotIndex )
{
    if ( vk.captureRing[slotIndex].buffer != VK_NULL_HANDLE ) {
        qvkDestroyBuffer( vk.device, vk.captureRing[slotIndex].buffer, NULL );
        vk.captureRing[slotIndex].buffer = VK_NULL_HANDLE;
    }
    if ( vk.captureRing[slotIndex].memory != VK_NULL_HANDLE ) {
        qvkFreeMemory( vk.device, vk.captureRing[slotIndex].memory, NULL );
        vk.captureRing[slotIndex].memory = VK_NULL_HANDLE;
    }
    vk.captureRing[slotIndex].mapped = NULL;
    vk.captureRing[slotIndex].size = 0;
}

// newjk: a host-visible buffer of the slot's size; the slot is reserved, so the GPU no longer uses the old one
qboolean vk_capture_alloc_slot( int slotIndex )
{
    const VkDeviceSize size = (VkDeviceSize)vk.captureRing[slotIndex].width * vk.captureRing[slotIndex].height * 4;
    VkBufferCreateInfo bi;
    VkMemoryRequirements mr;
    VkMemoryAllocateInfo ai;
    VkMemoryPropertyFlags flags = 0;
    VkResult res;

    if ( vk.captureRing[slotIndex].buffer != VK_NULL_HANDLE && vk.captureRing[slotIndex].size == size )
        return qtrue;

    vk_capture_destroy_slot_buffer( slotIndex );

    Com_Memset( &bi, 0, sizeof( bi ) );
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size = size;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    res = qvkCreateBuffer( vk.device, &bi, NULL, &vk.captureRing[slotIndex].buffer );
    if ( res != VK_SUCCESS )
        goto fail;

    qvkGetBufferMemoryRequirements( vk.device, vk.captureRing[slotIndex].buffer, &mr );
    Com_Memset( &ai, 0, sizeof( ai ) );
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = mr.size;
    ai.memoryTypeIndex = vk_find_memory_type_lazy( mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, &flags );
    if ( ai.memoryTypeIndex == ~0U )
        ai.memoryTypeIndex = vk_find_memory_type_lazy( mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, &flags );
    if ( ai.memoryTypeIndex == ~0U )
        ai.memoryTypeIndex = vk_find_memory_type_lazy( mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, &flags );
    if ( ai.memoryTypeIndex == ~0U ) {
        res = VK_ERROR_FEATURE_NOT_PRESENT;
        goto fail;
    }

    res = qvkAllocateMemory( vk.device, &ai, NULL, &vk.captureRing[slotIndex].memory );
    if ( res != VK_SUCCESS )
        goto fail;
    res = qvkBindBufferMemory( vk.device, vk.captureRing[slotIndex].buffer, vk.captureRing[slotIndex].memory, 0 );
    if ( res != VK_SUCCESS )
        goto fail;
    res = qvkMapMemory( vk.device, vk.captureRing[slotIndex].memory, 0, VK_WHOLE_SIZE, 0, (void **)&vk.captureRing[slotIndex].mapped );
    if ( res != VK_SUCCESS )
        goto fail;

    vk.captureRing[slotIndex].size = size;
    vk.captureRing[slotIndex].coherent = ( flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT ) ? qtrue : qfalse;
    return qtrue;

fail:
    if ( res == VK_ERROR_DEVICE_LOST )
        vk_set_device_lost( "capture buffer" );
    else
        ri.Printf( PRINT_WARNING, "Capture buffer %ux%u: %s\n", vk.captureRing[slotIndex].width, vk.captureRing[slotIndex].height, vk_result_string( res ) );
    vk_capture_destroy_slot_buffer( slotIndex );
    return qfalse;
}

// newjk: frees the ring's buffers; all abandons outstanding grabs too (the GPU must be idle)
void vk_capture_free_ring( qboolean all )
{
    int i;

    for ( i = 0; i < VK_CAPTURE_RING; i++ ) {
        if ( all || vk.captureRing[i].state == CAPSLOT_FREE ) {
            vk_capture_destroy_slot_buffer( i );
            vk.captureRing[i].state = CAPSLOT_FREE;
        }
    }
    if ( all ) {
        vk.captureRingHead = vk.captureRingTail = 0;
        vk.captureRingGeneration++;
    }
}

// newjk: drops outstanding grabs and their destination pointers; the buffers stay, this frame's commands may use them
void vk_capture_abandon_ring( void )
{
    int i;

    for ( i = 0; i < VK_CAPTURE_RING; i++ ) {
        vk.captureRing[i].state = CAPSLOT_FREE;
        vk.captureRing[i].dst = NULL;
    }
    vk.captureRingHead = vk.captureRingTail = 0;
    vk.captureRingGeneration++;
}

// newjk: after a command list ran, grabs that never reached a submit are failed
void vk_capture_sweep( void )
{
    int i;

    for ( i = 0; i < VK_CAPTURE_RING; i++ ) {
        if ( vk.captureRing[i].state == CAPSLOT_QUEUED || vk.captureRing[i].state == CAPSLOT_RECORDED )
            vk.captureRing[i].state = CAPSLOT_FAILED;
    }
}

// newjk: goes on with the main attachments after something else interrupted their pass
static void vk_resume_main_pass( void )
{
    VkCommandBuffer cb = vk.cmd->command_buffer;
    uint32_t i, numSets;

    // resume: refraction.extract is the main attachment set with everything loaded and stored
    vk.renderPassIndex = RENDER_PASS_MAIN;
    vk.renderWidth = glConfig.vidWidth;
    vk.renderHeight = glConfig.vidHeight;
    vk.renderScaleX = vk.renderScaleY = 1.0f;
    vk_begin_render_pass( vk.render_pass.refraction.extract.handle, vk.framebuffers.main[vk.cmd->swapchain_image_index], qfalse, vk.renderWidth, vk.renderHeight );

    // the capture pipeline clobbered the bound pipeline, set 0 and the push constants
    vk.cmd->last_pipeline = VK_NULL_HANDLE;
    vk.cmd->depth_range = DEPTH_RANGE_COUNT;
    Com_Memset( &vk.cmd->scissor_rect, 0, sizeof( vk.cmd->scissor_rect ) );
    vk_update_mvp( NULL );
    numSets = ( vk.maxBoundDescriptorSets >= VK_DESC_COUNT ) ? VK_DESC_COUNT : 4;
    for ( i = 0; i < numSets; i++ ) {
        if ( vk.cmd->descriptor_set.current[i] == VK_NULL_HANDLE )
            continue;
        if ( i == VK_DESC_UNIFORM ) {
            uint32_t offsets[VK_DESC_UNIFORM_COUNT], offset_count = 0;

            offsets[offset_count++] = vk.cmd->descriptor_set.offset[i];
            offsets[offset_count++] = vk.cmd->descriptor_set.offset[VK_DESC_UNIFORM_CAMERA_BINDING];
            offsets[offset_count++] = vk.cmd->descriptor_set.offset[VK_DESC_UNIFORM_ENTITY_BINDING];
            offsets[offset_count++] = vk.cmd->descriptor_set.offset[VK_DESC_UNIFORM_BONES_BINDING];
            offsets[offset_count++] = vk.cmd->descriptor_set.offset[VK_DESC_UNIFORM_FOGS_BINDING];
            offsets[offset_count++] = vk.cmd->descriptor_set.offset[VK_DESC_UNIFORM_GLOBAL_BINDING];
            qvkCmdBindDescriptorSets( cb, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.pipeline_layout, i, 1, &vk.cmd->descriptor_set.current[i], offset_count, offsets );
        } else {
            qvkCmdBindDescriptorSets( cb, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.pipeline_layout, i, 1, &vk.cmd->descriptor_set.current[i], 0, NULL );
        }
    }
}

// newjk: keeps the frame as it is now, what follows is drawn on top
void vk_hold_frame( int slot )
{
    if ( vk.deviceLost || vk.frame_count == 0 || !vk.fboActive || !vk.refractionActive || vk.renderPassIndex == RENDER_PASS_SCREENMAP )
        return;

    if ( vk.bloomActive ) {
        vk.cmd->last_pipeline = VK_NULL_HANDLE;
        vk_bloom();
    }

    vk_end_render_pass();
    vk_record_held_frame( slot );
    vk_resume_main_pass();
}

/*
	newjk: grabs the frame as it is now (the cgame/ui boundary): ends the current pass, runs the capture
	pass (gamma, downsample) into vk.capture.image, copies that into the slot's host buffer, then resumes
	the main attachments with everything loaded so ui and console draw on top, outside the grab.
*/
void vk_capture_frame( int slotIndex, qboolean clearAfter )
{
    VkCommandBuffer cb = vk.cmd->command_buffer;
    VkImageMemoryBarrier ib;
    VkBufferMemoryBarrier bb;
    VkBufferImageCopy region;

    vk_end_render_pass();

    vk_begin_render_pass( vk.render_pass.capture.handle, vk.framebuffers.capture, qfalse, gls.captureWidth, gls.captureHeight );
    qvkCmdBindPipeline( cb, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.capture_pipeline );
    qvkCmdBindDescriptorSets( cb, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.pipeline_layout_post_process, 0, 1, &vk.color_descriptor, 0, NULL );
    qvkCmdDraw( cb, 4, 1, 0, 0 );
    vk_end_render_pass();

    // capture pass writes -> copy reads
    Com_Memset( &ib, 0, sizeof( ib ) );
    ib.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    ib.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    ib.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    ib.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    ib.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = vk.capture.image;
    ib.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ib.subresourceRange.levelCount = 1;
    ib.subresourceRange.layerCount = 1;
    // the source stages include the capture pass's external dependency (fragment shader), so the two chain
    qvkCmdPipelineBarrier( cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &ib );

    Com_Memset( &region, 0, sizeof( region ) );
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent.width = gls.captureWidth;
    region.imageExtent.height = gls.captureHeight;
    region.imageExtent.depth = 1;
    qvkCmdCopyImageToBuffer( cb, vk.capture.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, vk.captureRing[slotIndex].buffer, 1, &region );

    // copy writes -> host reads
    Com_Memset( &bb, 0, sizeof( bb ) );
    bb.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    bb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    bb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    bb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bb.buffer = vk.captureRing[slotIndex].buffer;
    bb.size = VK_WHOLE_SIZE;
    qvkCmdPipelineBarrier( cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, NULL, 1, &bb, 0, NULL );

    // copy reads -> a later capture pass in this frame (screenshot) writes
    ib.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    ib.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    // and the next capture pass's external dependency waits on the fragment shader stage
    qvkCmdPipelineBarrier( cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &ib );

    vk_resume_main_pass();

    if ( clearAfter ) {
        VkClearAttachment attachment;
        VkClearRect rect;

        Com_Memset( &attachment, 0, sizeof( attachment ) );
        attachment.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        attachment.colorAttachment = 0;
        attachment.clearValue.color.float32[3] = 1.0f;
        Com_Memset( &rect, 0, sizeof( rect ) );
        rect.rect.extent.width = glConfig.vidWidth;
        rect.rect.extent.height = glConfig.vidHeight;
        rect.layerCount = 1;
        qvkCmdClearAttachments( cb, 1, &attachment, 1, &rect );
    }
}

void vk_read_pixels( byte *buffer, uint32_t width, uint32_t height )
{
    VkCommandBuffer command_buffer;
    VkDeviceMemory memory;
    VkMemoryRequirements memory_requirements;
    VkMemoryPropertyFlags memory_reqs;
    VkMemoryPropertyFlags memory_flags;
    VkMemoryAllocateInfo alloc_info;
    VkImageSubresource subresource;
    VkSubresourceLayout layout;
    VkImageCreateInfo desc;
    VkImage srcImage;
    VkImageLayout srcImageLayout;
    VkImage dstImage;
    byte *buffer_ptr;
    byte *data;
    uint32_t pixel_width;
    uint32_t i, n;
    qboolean invalidate_ptr;

    VK_CHECK(qvkWaitForFences(vk.device, 1, &vk.cmd->rendering_finished_fence, VK_FALSE, 1e12));

    if (vk.fboActive) {
        if (vk.capture.image) {
            // dedicated capture buffer
            srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            srcImage = vk.capture.image;
        }
        else {
            srcImageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            srcImage = vk.color_image;
        }
    }
    else {
        srcImageLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        srcImage = vk.swapchain_images[vk.cmd->swapchain_image_index];
    }

    Com_Memset(&desc, 0, sizeof(desc));

    // Create image in host visible memory to serve as a destination for framebuffer pixels.
    desc.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    desc.pNext = NULL;
    desc.flags = 0;
    desc.imageType = VK_IMAGE_TYPE_2D;
    desc.format = vk.capture_format;
    desc.extent.width = width;
    desc.extent.height = height;
    desc.extent.depth = 1;
    desc.mipLevels = 1;
    desc.arrayLayers = 1;
    desc.samples = VK_SAMPLE_COUNT_1_BIT;
    desc.tiling = VK_IMAGE_TILING_LINEAR;
    desc.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    desc.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    desc.queueFamilyIndexCount = 0;
    desc.pQueueFamilyIndices = NULL;
    desc.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VK_CHECK(qvkCreateImage(vk.device, &desc, NULL, &dstImage));

    qvkGetImageMemoryRequirements(vk.device, dstImage, &memory_requirements);

    alloc_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc_info.pNext = NULL;
    alloc_info.allocationSize = memory_requirements.size;

    // host_cached bit is desirable for fast reads
    memory_reqs = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    alloc_info.memoryTypeIndex = vk_find_memory_type_lazy(memory_requirements.memoryTypeBits, memory_reqs, &memory_flags);
    if (alloc_info.memoryTypeIndex == ~0) {
        // try less explicit flags, without host_coherent
        memory_reqs = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
        alloc_info.memoryTypeIndex = vk_find_memory_type_lazy(memory_requirements.memoryTypeBits, memory_reqs, &memory_flags);
        if (alloc_info.memoryTypeIndex == ~0U) {
            // slowest case
            memory_reqs = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            alloc_info.memoryTypeIndex = vk_find_memory_type_lazy(memory_requirements.memoryTypeBits, memory_reqs, &memory_flags);
            if (alloc_info.memoryTypeIndex == ~0U) {
                ri.Error(ERR_FATAL, "%s(): failed to find matching memory type for image capture", __func__);
            }
        }
    }

    if (memory_flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) {
        invalidate_ptr = qfalse;
    }
    else {
        // according to specification - must be performed if host_coherent is not set
        invalidate_ptr = qtrue;
    }

    VK_ALLOCATE_MEMORY_CHECK(vk.device, &alloc_info, &memory, "read pixels");
    VK_CHECK( qvkBindImageMemory( vk.device, dstImage, memory, 0 ) );

    command_buffer = vk_begin_command_buffer();

    if (srcImageLayout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) {
        vk_record_image_layout_transition( command_buffer, srcImage, VK_IMAGE_ASPECT_COLOR_BIT,
            srcImageLayout,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            0, 0);
    }

    vk_record_image_layout_transition( command_buffer, dstImage, VK_IMAGE_ASPECT_COLOR_BIT,
        VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, 0 );

    // end_command_buffer( command_buffer );

    // command_buffer = begin_command_buffer();

    if (vk.blitEnabled) {
        VkImageBlit region;

        region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.srcSubresource.mipLevel = 0;
        region.srcSubresource.baseArrayLayer = 0;
        region.srcSubresource.layerCount = 1;
        region.srcOffsets[0].x = 0;
        region.srcOffsets[0].y = 0;
        region.srcOffsets[0].z = 0;
        region.srcOffsets[1].x = width;
        region.srcOffsets[1].y = height;
        region.srcOffsets[1].z = 1;
        region.dstSubresource = region.srcSubresource;
        region.dstOffsets[0] = region.srcOffsets[0];
        region.dstOffsets[1] = region.srcOffsets[1];

        qvkCmdBlitImage(command_buffer, srcImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dstImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region, VK_FILTER_NEAREST);

    }
    else {
        VkImageCopy region;

        region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.srcSubresource.mipLevel = 0;
        region.srcSubresource.baseArrayLayer = 0;
        region.srcSubresource.layerCount = 1;
        region.srcOffset.x = 0;
        region.srcOffset.y = 0;
        region.srcOffset.z = 0;
        region.dstSubresource = region.srcSubresource;
        region.dstOffset = region.srcOffset;
        region.extent.width = width;
        region.extent.height = height;
        region.extent.depth = 1;

        qvkCmdCopyImage(command_buffer, srcImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dstImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    }

    vk_end_command_buffer( command_buffer, __func__ );

    // Copy data from destination image to memory buffer.
    subresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    subresource.mipLevel = 0;
    subresource.arrayLayer = 0;

    qvkGetImageSubresourceLayout(vk.device, dstImage, &subresource, &layout);

    VK_CHECK(qvkMapMemory(vk.device, memory, 0, VK_WHOLE_SIZE, 0, (void**)&data));

    if (invalidate_ptr)
    {
        VkMappedMemoryRange range;
        range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        range.pNext = NULL;
        range.memory = memory;
        range.size = VK_WHOLE_SIZE;
        range.offset = 0;
        qvkInvalidateMappedMemoryRanges(vk.device, 1, &range);
    }

    data += layout.offset;

    switch (vk.capture_format) {
        case VK_FORMAT_B4G4R4A4_UNORM_PACK16: pixel_width = 2; break;
        case VK_FORMAT_R16G16B16A16_UNORM: pixel_width = 8; break;
        default: pixel_width = 4; break;
    }

    buffer_ptr = buffer + width * (height - 1) * 3;
    for (i = 0; i < height; i++) {
        switch (pixel_width) {
        case 2: {
            uint16_t* src = (uint16_t*)data;
            for (n = 0; n < width; n++) {
                buffer_ptr[n * 3 + 0] = ((src[n] >> 12) & 0xF) << 4;
                buffer_ptr[n * 3 + 1] = ((src[n] >> 8) & 0xF) << 4;
                buffer_ptr[n * 3 + 2] = ((src[n] >> 4) & 0xF) << 4;
            }
        } break;

        case 4: {
            for (n = 0; n < width; n++) {
                Com_Memcpy(&buffer_ptr[n * 3], &data[n * 4], 3);
                //buffer_ptr[n*3+0] = data[n*4+0];
                //buffer_ptr[n*3+1] = data[n*4+1];
                //buffer_ptr[n*3+2] = data[n*4+2];
            }
        } break;

        case 8: {
            const uint16_t* src = (uint16_t*)data;
            for (n = 0; n < width; n++) {
                buffer_ptr[n * 3 + 0] = src[n * 4 + 0] >> 8;
                buffer_ptr[n * 3 + 1] = src[n * 4 + 1] >> 8;
                buffer_ptr[n * 3 + 2] = src[n * 4 + 2] >> 8;
            }
        } break;
        }
        buffer_ptr -= width * 3;
        data += layout.rowPitch;
    }

    if (is_bgr(vk.capture_format)) {
        buffer_ptr = buffer;
        for (i = 0; i < width * height; i++) {
            byte tmp = buffer_ptr[0];
            buffer_ptr[0] = buffer_ptr[2];
            buffer_ptr[2] = tmp;
            buffer_ptr += 3;
        }
    }

    qvkDestroyImage( vk.device, dstImage, VK_NULL_HANDLE );
    VK_FREE_MEMORY( vk.device, memory );

    // restore previous layout
    if ( srcImageLayout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL ) {
        command_buffer = vk_begin_command_buffer();

        vk_record_image_layout_transition( command_buffer, srcImage, VK_IMAGE_ASPECT_COLOR_BIT,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            srcImageLayout, 0, 0 );

        vk_end_command_buffer( command_buffer, "restore layout" );
    }
}