/**************************************************************************/
/*  spatial_upscaler.cpp                                                  */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#include "spatial_upscaler.h"

#include "core/os/mutex.h"
#include "core/templates/hash_map.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"

namespace {

Mutex &get_plugin_mutex() {
	static Mutex mutex;
	return mutex;
}

HashMap<int, SpatialUpscaler *> &get_plugin_registry() {
	static HashMap<int, SpatialUpscaler *> registry;
	return registry;
}

} // namespace

void SpatialUpscaler::process_with_context(const Context &p_context) {
	process(p_context.render_buffers, p_context.source_texture, p_context.destination_texture);
}

void SpatialUpscaler::register_plugin(RSE::ViewportScaling3DMode p_mode, SpatialUpscaler *p_upscaler) {
	MutexLock lock(get_plugin_mutex());
	if (p_upscaler == nullptr) {
		get_plugin_registry().erase(int(p_mode));
	} else {
		get_plugin_registry()[int(p_mode)] = p_upscaler;
	}
}

void SpatialUpscaler::unregister_plugin(RSE::ViewportScaling3DMode p_mode, SpatialUpscaler *p_upscaler) {
	MutexLock lock(get_plugin_mutex());
	HashMap<int, SpatialUpscaler *> &registry = get_plugin_registry();
	HashMap<int, SpatialUpscaler *>::Iterator E = registry.find(int(p_mode));
	if (E && (p_upscaler == nullptr || E->value == p_upscaler)) {
		registry.remove(E);
	}
}

SpatialUpscaler *SpatialUpscaler::get_plugin(RSE::ViewportScaling3DMode p_mode) {
	MutexLock lock(get_plugin_mutex());
	HashMap<int, SpatialUpscaler *> &registry = get_plugin_registry();
	HashMap<int, SpatialUpscaler *>::Iterator E = registry.find(int(p_mode));
	return E ? E->value : nullptr;
}

bool SpatialUpscaler::has_plugin(RSE::ViewportScaling3DMode p_mode) {
	return get_plugin(p_mode) != nullptr;
}

void SpatialUpscaler::clear_plugins() {
	MutexLock lock(get_plugin_mutex());
	get_plugin_registry().clear();
}
