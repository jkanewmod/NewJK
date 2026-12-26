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

static void vk_restore_window_target( void );

void vk_restart_swapchain( const char *funcname )
{
    uint32_t i;
    VkResult res;
    ri.Printf( PRINT_WARNING, "%s(): restarting swapchain...\n", funcname );
    vk_debug( "Restarting swapchain \n" );

    vk_wait_idle();

    // newjk: every submit has finished, and the fences recreated below say nothing about them
    vk.completedSerial = vk.frameSerial;

    for ( i = 0; i < NUM_COMMAND_BUFFERS; i++ ) {
        qvkResetCommandBuffer( vk.tess[i].command_buffer, 0 );
    }

#ifdef USE_UPLOAD_QUEUE
	qvkResetCommandBuffer( vk.staging_command_buffer, 0 );

#endif

    vk_destroy_pipelines(qfalse);
    vk_destroy_framebuffers();
    vk_destroy_render_passes();
    vk_destroy_attachments();
    vk_destroy_swapchain();
    vk_destroy_sync_primitives();

    vk_select_surface_format( vk.physical_device, vk.surface );
    vk_setup_surface_formats( vk.physical_device );

    vk_create_sync_primitives();
    vk_create_swapchain( vk.physical_device, vk.device, vk.surface, vk.present_format, &vk.swapchain );
    // newjk: a capture target that no longer fits falls back to the window target
    res = vk_create_attachments();
    if ( res != VK_SUCCESS && !vk.deviceLost && vk.captureTarget.active ) {
        ri.Printf( PRINT_WARNING, "Capture target %ux%u: %s, using the window target\n", vk.captureTarget.width, vk.captureTarget.height, vk_result_string( res ) );
        vk_destroy_attachments();
        vk_restore_window_target();
        vk_set_black_bars();
        res = vk_create_attachments();
        vk_print_render_config();
    }
    if ( res != VK_SUCCESS && !vk.deviceLost )
        ri.Error( ERR_FATAL, "Vulkan: could not recreate the render targets (%s)", vk_result_string( res ) );
    vk_create_render_passes();
    vk_create_framebuffers();

    vk_update_attachment_descriptors();
    vk_update_post_process_pipelines();
}

// newjk: rebuilds everything sized from glConfig.vid* and gls.capture*; the swapchain stays
static VkResult vk_recreate_render_targets( void )
{
	VkResult res;

	vk_destroy_pipelines( qfalse );
	vk_destroy_framebuffers();
	vk_destroy_render_passes();
	vk_destroy_attachments();

	res = vk_create_attachments();
	if ( res != VK_SUCCESS )
		return res;

	vk_set_black_bars();
	vk_create_render_passes();
	vk_create_framebuffers();

	vk_update_attachment_descriptors();
	vk_update_post_process_pipelines();
	return VK_SUCCESS;
}

static void vk_restore_window_target( void )
{
	glConfig.vidWidth = vk.captureTarget.savedVidWidth;
	glConfig.vidHeight = vk.captureTarget.savedVidHeight;
	gls.captureWidth = vk.captureTarget.savedCapW;
	gls.captureHeight = vk.captureTarget.savedCapH;
	vk.blitFilter = vk.captureTarget.savedBlitFilter;
	vk.captureTarget.active = qfalse;
	vk.captureTarget.width = vk.captureTarget.height = 0;
	vk.captureTarget.outWidth = vk.captureTarget.outHeight = 0;
	R_Set2DRatio();
}

/*
	newjk: renders into an offscreen target of width x height (the output times ssaa) instead of the
	window's; the capture image holds the output size. 0,0,0 goes back to the window target. qfalse
	when the size is out of limits or does not fit in memory, in which case the window target is in use.
*/
qboolean RE_SetCaptureTarget( int width, int height, int ssaa )
{
	const qboolean releaseAsked = (qboolean)( width == 0 && height == 0 );
	qboolean release = releaseAsked;
	VkResult res;
	uint32_t i;

	if ( release && !vk.captureTarget.active )
		return qtrue;

	if ( !release ) {
		if ( ( ssaa != 1 && ssaa != 2 ) || width <= 0 || height <= 0 || ( width % ssaa ) || ( height % ssaa ) ) {
			release = qtrue;
		}
		else if ( (uint32_t)width > vk.maxTargetWidth || (uint32_t)height > vk.maxTargetHeight ) {
			ri.Printf( PRINT_WARNING, "Capture target %dx%d exceeds the device limit of %ux%u\n",
				width, height, vk.maxTargetWidth, vk.maxTargetHeight );
			release = qtrue;
		}
		else if ( vk.captureTarget.active && vk.captureTarget.width == (uint32_t)width && vk.captureTarget.height == (uint32_t)height
			&& vk.captureTarget.outWidth == (uint32_t)( width / ssaa ) && vk.captureTarget.outHeight == (uint32_t)( height / ssaa ) ) {
			return qtrue;
		}

		// a refused target leaves the window target in use, as qfalse promises
		if ( release && !vk.captureTarget.active )
			return qfalse;
	}

	// nothing can be rebuilt now; on release the client's buffers must still be forgotten (a cgame unload may follow)
	if ( !vk.active || !vk.fboActive || vk.frame_count || vk.deviceLost ) {
		if ( release ) {
			vk_capture_abandon_ring();
			vk_restore_window_target();
		}
		return releaseAsked;
	}

	res = qvkDeviceWaitIdle( vk.device );
	if ( res == VK_ERROR_DEVICE_LOST ) {
		vk_set_device_lost( "vkDeviceWaitIdle" );
		if ( release )
			vk_restore_window_target();
		return releaseAsked;
	}

	for ( i = 0; i < NUM_COMMAND_BUFFERS; i++ ) {
		qvkResetCommandBuffer( vk.tess[i].command_buffer, 0 );
	}

	// outstanding grabs belong to the old target
	vk_capture_free_ring( qtrue );

	if ( !vk.captureTarget.active ) {
		vk.captureTarget.savedVidWidth = glConfig.vidWidth;
		vk.captureTarget.savedVidHeight = glConfig.vidHeight;
		vk.captureTarget.savedCapW = gls.captureWidth;
		vk.captureTarget.savedCapH = gls.captureHeight;
		vk.captureTarget.savedBlitFilter = vk.blitFilter;
	}

	if ( release ) {
		vk_restore_window_target();
	}
	else {
		vk.captureTarget.active = qtrue;
		vk.captureTarget.width = width;
		vk.captureTarget.height = height;
		vk.captureTarget.outWidth = width / ssaa;
		vk.captureTarget.outHeight = height / ssaa;
		glConfig.vidWidth = width;
		glConfig.vidHeight = height;
		gls.captureWidth = vk.captureTarget.outWidth;
		gls.captureHeight = vk.captureTarget.outHeight;
		// the capture pass's 2:1 downsample is one bilinear tap per output pixel, the 2x2 average
		vk.blitFilter = GL_LINEAR;
		R_Set2DRatio();
	}

	res = vk_recreate_render_targets();
	if ( res != VK_SUCCESS ) {
		if ( vk.deviceLost )
			return qfalse;

		ri.Printf( PRINT_WARNING, "Capture target %dx%d: %s, using the window target\n", width, height, vk_result_string( res ) );
		vk_restore_window_target();
		res = vk_recreate_render_targets();
		if ( res != VK_SUCCESS && !vk.deviceLost )
			ri.Error( ERR_FATAL, "Vulkan: could not recreate the window render target (%s)", vk_result_string( res ) );
		vk_print_render_config();
		return qfalse;
	}

	vk_print_render_config();
	return (qboolean)( releaseAsked || !release );
}

void RE_GetCaptureLimits( int *maxWidth, int *maxHeight )
{
	*maxWidth = (int)vk.maxTargetWidth;
	*maxHeight = (int)vk.maxTargetHeight;
}

// newjk: whether the window's surface is now a different size from the current swapchain
qboolean vk_surface_size_changed( void )
{
	VkSurfaceCapabilitiesKHR caps;

	if ( qvkGetPhysicalDeviceSurfaceCapabilitiesKHR( vk.physical_device, vk.surface, &caps ) != VK_SUCCESS )
		return qtrue;

	// the swapchain decides the size, or the window is minimized
	if ( caps.currentExtent.width == 0xffffffff || caps.currentExtent.width == 0 || caps.currentExtent.height == 0 )
		return qfalse;

	return (qboolean)( caps.currentExtent.width != gls.windowWidth || caps.currentExtent.height != gls.windowHeight );
}

static const char *vk_pmode_to_str( VkPresentModeKHR mode )
{
    static char buf[32];

    switch ( mode ) {
        case VK_PRESENT_MODE_IMMEDIATE_KHR:     return "IMMEDIATE";
        case VK_PRESENT_MODE_MAILBOX_KHR:       return "MAILBOX";
        case VK_PRESENT_MODE_FIFO_KHR:          return "FIFO";
        case VK_PRESENT_MODE_FIFO_RELAXED_KHR:  return "FIFO_RELAXED";
        case VK_PRESENT_MODE_FIFO_LATEST_READY_EXT: return "FIFO_LATEST_READY";
        default: Com_sprintf(buf, sizeof(buf), "mode#%x", mode); return buf;
    };
}

void vk_create_swapchain( VkPhysicalDevice physical_device, VkDevice device, 
    VkSurfaceKHR surface, VkSurfaceFormatKHR surface_format, VkSwapchainKHR *swapchain ) 
{
    int                         v;
    VkImageViewCreateInfo       view;
    VkSurfaceCapabilitiesKHR    surface_caps;
    VkExtent2D                  image_extent;
    uint32_t                    present_mode_count, i, image_count;
    VkPresentModeKHR            present_mode, *present_modes;
    VkSwapchainCreateInfoKHR    desc;
    qboolean                    mailbox_supported = qfalse;
    qboolean                    immediate_supported = qfalse;
    qboolean                    fifo_relaxed_supported = qfalse;
 

    VK_CHECK( qvkGetPhysicalDeviceSurfaceCapabilitiesKHR( physical_device, surface, &surface_caps ) );

    image_extent = surface_caps.currentExtent;
    if ( image_extent.width == 0xffffffff && image_extent.height == 0xffffffff ) {
        // newjk: the surface leaves the size to us (Wayland); r_blackBars needs the native window size,
        // and a capture target never sizes the window
        const uint32_t vidWidth = vk.captureTarget.active ? vk.captureTarget.savedVidWidth : (uint32_t)glConfig.vidWidth;
        const uint32_t vidHeight = vk.captureTarget.active ? vk.captureTarget.savedVidHeight : (uint32_t)glConfig.vidHeight;
        const uint32_t width = window.blackBars ? (uint32_t)window.drawableWidth : vidWidth;
        const uint32_t height = window.blackBars ? (uint32_t)window.drawableHeight : vidHeight;
        image_extent.width = MIN( surface_caps.maxImageExtent.width, MAX( surface_caps.minImageExtent.width, width ) );
        image_extent.height = MIN( surface_caps.maxImageExtent.height, MAX( surface_caps.minImageExtent.height, height ) );
    }

	/*
	newjk: a minimized window reports a 0x0 surface, which can't back a swapchain (and leads to a GPU
	crash later), so keep the last size until it's restored. Any other size must be used exactly: on
	Windows the surface's min/max/current extents are all equal, and a swapchain of any other size is
	reported out of date/suboptimal on every present, restarting it every frame (black screen). This
	also lets the size come back down after a briefly larger surface during startup (fullscreen mode
	switch, DPI-scaled initial window), since gls is synced to whatever extent is used below.
	*/
	if ( image_extent.width == 0 || image_extent.height == 0 ) {
		image_extent.width = gls.windowWidth;
		image_extent.height = gls.windowHeight;
	}

	// gls.windowWidth/Height is otherwise only ever set once, from the requested render
	// resolution (glConfig.vidWidth/vidHeight), and never re-synced from the actual Vulkan
	// surface size. If the compositor hands back a differently-sized surface (HiDPI/fractional
	// scaling, etc.), every viewport computed from gls.windowWidth/Height downstream (notably
	// the FBO->swapchain compositing pass in vk_pipelines.cpp) ends up smaller than the real
	// swapchain image, leaving the rest of the window undrawn/black. Keep it in sync with
	// whatever extent we actually end up creating the swapchain at.
	gls.windowWidth = image_extent.width;
	gls.windowHeight = image_extent.height;

	vk_set_black_bars();

    vk.clearAttachment = qtrue;

    if ( !vk.fboActive ) {
        // VK_IMAGE_USAGE_TRANSFER_DST_BIT is required by image clear operations.
        if ( ( surface_caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT ) == 0 ) {
            vk.clearAttachment = qfalse;
            ri.Printf( PRINT_WARNING, "VK_IMAGE_USAGE_TRANSFER_DST_BIT is not supported by the swapchain, \\r_clear might not work\n" );
        }

        // VK_IMAGE_USAGE_TRANSFER_SRC_BIT is required in order to take screenshots.
        if ( ( surface_caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT ) == 0 ) {
            ri.Error( ERR_FATAL, "create_swapchain: VK_IMAGE_USAGE_TRANSFER_SRC_BIT is not supported by the swapchain" );
        }
    }

    // determine present mode and swapchain image count
    VK_CHECK( qvkGetPhysicalDeviceSurfacePresentModesKHR( physical_device, surface, &present_mode_count, NULL ) );

    present_modes = (VkPresentModeKHR*)malloc( present_mode_count * sizeof( VkPresentModeKHR ) );
    //present_modes = (VkPresentModeKHR*)ri.Z_Malloc(present_mode_count * sizeof(VkPresentModeKHR));
    VK_CHECK( qvkGetPhysicalDeviceSurfacePresentModesKHR( physical_device, surface, &present_mode_count, present_modes ) );

    ri.Printf( PRINT_ALL, "----- Presentation modes -----\n" );

    for ( i = 0; i < present_mode_count; i++ ) {
        ri.Printf( PRINT_ALL, " %s\n", vk_pmode_to_str( present_modes[i] ) );
        
        switch ( present_modes[i] ) {
            case VK_PRESENT_MODE_MAILBOX_KHR: mailbox_supported = qtrue; break;
            case VK_PRESENT_MODE_IMMEDIATE_KHR: immediate_supported = qtrue; break;
            case VK_PRESENT_MODE_FIFO_RELAXED_KHR: fifo_relaxed_supported = qtrue; break;
            default: break;
        }
    }

    free( present_modes );

    if ( ( v = ri.Cvar_VariableIntegerValue( "r_swapInterval" ) ) != 0 ) {
        if ( v == 3 && mailbox_supported )
            present_mode = VK_PRESENT_MODE_MAILBOX_KHR;
        else if ( v == 2 && fifo_relaxed_supported )
            present_mode = VK_PRESENT_MODE_FIFO_RELAXED_KHR;
        else
            present_mode = VK_PRESENT_MODE_FIFO_KHR;
        image_count = MAX( MIN_SWAPCHAIN_IMAGES_FIFO, surface_caps.minImageCount );
    }
    else {
        if ( immediate_supported ) {
            present_mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
            image_count = MAX( MIN_SWAPCHAIN_IMAGES_IMM, surface_caps.minImageCount );
        }
        else if ( mailbox_supported ) {
            present_mode = VK_PRESENT_MODE_MAILBOX_KHR;
            image_count = MAX( MIN_SWAPCHAIN_IMAGES_MAILBOX, surface_caps.minImageCount );
        }
        else if ( fifo_relaxed_supported ) {
            present_mode = VK_PRESENT_MODE_FIFO_RELAXED_KHR;
            image_count = MAX( MIN_SWAPCHAIN_IMAGES_FIFO, surface_caps.minImageCount );
        }
        else {
            present_mode = VK_PRESENT_MODE_FIFO_KHR;
            image_count = MAX( MIN_SWAPCHAIN_IMAGES_FIFO, surface_caps.minImageCount );
        }
    }

    if (image_count < 2) {
        image_count = 2;
    }

    if ( surface_caps.maxImageCount == 0 && present_mode == VK_PRESENT_MODE_FIFO_KHR ) {
		image_count = MAX( MIN_SWAPCHAIN_IMAGES_FIFO_0, surface_caps.minImageCount );
	} else if ( surface_caps.maxImageCount > 0 ) {
        image_count = MIN( MIN( image_count, surface_caps.maxImageCount ), MAX_SWAPCHAIN_IMAGES );
    }

    ri.Printf( PRINT_ALL, "selected presentation mode: %s, image count: %i\n", vk_pmode_to_str( present_mode ), image_count );

    // create swap chain
    desc.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    desc.pNext = NULL;
    desc.flags = 0;
    desc.surface = surface;
    desc.minImageCount = image_count;
    desc.imageFormat = surface_format.format;
    desc.imageColorSpace = surface_format.colorSpace;
    desc.imageExtent = image_extent;
    desc.imageArrayLayers = 1;
    desc.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

    if ( !vk.fboActive )
        desc.imageUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    else if ( surface_caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT )
        desc.imageUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT; // the splash writes the swapchain image directly
    vk.swapchainTransferDst = (qboolean)( ( desc.imageUsage & VK_IMAGE_USAGE_TRANSFER_DST_BIT ) != 0 );

    desc.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    desc.queueFamilyIndexCount = 0;
    desc.pQueueFamilyIndices = NULL;
    desc.preTransform = surface_caps.currentTransform;
    //desc.compositeAlpha = get_composite_alpha( surface_caps.supportedCompositeAlpha );
    desc.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    desc.presentMode = present_mode;
    desc.clipped = VK_TRUE;
    desc.oldSwapchain = VK_NULL_HANDLE;

    VK_CHECK( qvkCreateSwapchainKHR( device, &desc, NULL, swapchain ) );

    VK_CHECK( qvkGetSwapchainImagesKHR( vk.device, vk.swapchain, &vk.swapchain_image_count, NULL ) );
    vk.swapchain_image_count = MIN(vk.swapchain_image_count, MAX_SWAPCHAIN_IMAGES );
    VK_CHECK( qvkGetSwapchainImagesKHR( vk.device, vk.swapchain, &vk.swapchain_image_count, vk.swapchain_images ) );

    for ( i = 0; i < vk.swapchain_image_count; i++ ) {

        view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view.pNext = NULL;
        view.flags = 0;
        view.image = vk.swapchain_images[i];
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = vk.present_format.format;
        view.components.r = VK_COMPONENT_SWIZZLE_IDENTITY;
        view.components.g = VK_COMPONENT_SWIZZLE_IDENTITY;
        view.components.b = VK_COMPONENT_SWIZZLE_IDENTITY;
        view.components.a = VK_COMPONENT_SWIZZLE_IDENTITY;
        view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        view.subresourceRange.baseMipLevel = 0;
        view.subresourceRange.levelCount = 1;
        view.subresourceRange.baseArrayLayer = 0;
        view.subresourceRange.layerCount = 1;

        VK_CHECK( qvkCreateImageView( vk.device, &view, NULL, &vk.swapchain_image_views[i] ) );

        VK_SET_OBJECT_NAME( vk.swapchain_images[i], va( "swapchain image %i", i ), VK_DEBUG_REPORT_OBJECT_TYPE_IMAGE_EXT );
        VK_SET_OBJECT_NAME( vk.swapchain_image_views[i], va( "swapchain image %i", i ), VK_DEBUG_REPORT_OBJECT_TYPE_IMAGE_VIEW_EXT );
    }

	for ( i = 0; i < vk.swapchain_image_count; i++ ) {
		VkSemaphoreCreateInfo s;
		s.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
		s.pNext = NULL;
		s.flags = 0;
		VK_CHECK( qvkCreateSemaphore( vk.device, &s, NULL, &vk.swapchain_rendering_finished[i] ) );
		VK_SET_OBJECT_NAME( vk.swapchain_rendering_finished[i], va( "swapchain_rendering_finished semaphore %i", i ), VK_DEBUG_REPORT_OBJECT_TYPE_SEMAPHORE_EXT );
	}
#if 0
    if ( vk.initSwapchainLayout != VK_IMAGE_LAYOUT_UNDEFINED ) {
        VkCommandBuffer command_buffer = vk_begin_command_buffer();

        for (i = 0; i < vk.swapchain_image_count; i++) {
            vk_record_image_layout_transition( command_buffer, vk.swapchain_images[i], VK_IMAGE_ASPECT_COLOR_BIT,
                VK_IMAGE_LAYOUT_UNDEFINED,
                vk.initSwapchainLayout, 0, 0 );
        }
        
        vk_end_command_buffer( command_buffer, __func__ );
    }
#endif
	for ( i = 0; i < vk.swapchain_image_count; i++ ) {
		if ( vk.initSwapchainLayout != VK_IMAGE_LAYOUT_UNDEFINED ) {
			// The Vulkan spec states : Use of a presentable image must occur only after the image is returned by vkAcquireNextImageKHR,
			// and before it is released by vkQueuePresentKHR.
			// This includes transitioning the image layout and rendering commands(https ://docs.vulkan.org/refpages/latest/refpages/source/VkSwapchainKHR.html#_description)
			vk.swapchain_images_inited[i] = qfalse;
		} else {
			vk.swapchain_images_inited[i] = qtrue; // assume undefined layout
		}
	}
}

void vk_destroy_swapchain ( void ) {
    uint32_t i;

    for ( i = 0; i < vk.swapchain_image_count; i++ ) {
        if ( vk.swapchain_image_views[i] != VK_NULL_HANDLE ) {
            qvkDestroyImageView( vk.device, vk.swapchain_image_views[i], NULL );
            vk.swapchain_image_views[i] = VK_NULL_HANDLE;
        }
		if ( vk.swapchain_rendering_finished[i] != VK_NULL_HANDLE ) {
			qvkDestroySemaphore( vk.device, vk.swapchain_rendering_finished[i], NULL );
			vk.swapchain_rendering_finished[i] = VK_NULL_HANDLE;
		}
    }

    qvkDestroySwapchainKHR( vk.device, vk.swapchain, NULL );
}