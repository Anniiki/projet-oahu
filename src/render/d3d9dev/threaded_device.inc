// The device given to the application when the rendering has a
// thread of its own. Included by d3d9_device.cpp only, in its anonymous
// namespace. It queues the frequent calls for the real device; every other
// method first lets the queue empty, then runs on the calling thread, the
// rendering thread at rest. A queued call always answers D3D_OK (a refusal is
// still counted and named by the device); the loss of the device is answered
// by Present and TestCooperativeLevel, as in D3D9.

constexpr std::size_t kQueueBytes = 8U << 20;
// Presentations the application may be ahead of the rendering thread.
constexpr std::uint32_t kFramesAhead = 1;

class ThreadedDevice final : public IDirect3DDevice9 {
  public:
    explicit ThreadedDevice(Device& device) : device_(device) {
        QueryPerformanceFrequency(&frequency_);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        return device_.QueryInterface(riid, out);
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return device_.AddRef(); }
    ULONG STDMETHODCALLTYPE Release() override { return device_.Release(); }

    HRESULT STDMETHODCALLTYPE TestCooperativeLevel() override {
        return device_.usable() ? D3D_OK : rest().TestCooperativeLevel();
    }
    UINT STDMETHODCALLTYPE GetAvailableTextureMem() override {
        return rest().GetAvailableTextureMem();
    }
    HRESULT STDMETHODCALLTYPE EvictManagedResources() override {
        return rest().EvictManagedResources();
    }
    HRESULT STDMETHODCALLTYPE GetDirect3D(IDirect3D9** out) override {
        return device_.GetDirect3D(out);
    }
    HRESULT STDMETHODCALLTYPE GetDeviceCaps(D3DCAPS9* caps) override {
        return device_.GetDeviceCaps(caps);
    }
    HRESULT STDMETHODCALLTYPE GetDisplayMode(UINT swap,
                                             D3DDISPLAYMODE* mode) override {
        return device_.GetDisplayMode(swap, mode);
    }
    HRESULT STDMETHODCALLTYPE
    GetCreationParameters(D3DDEVICE_CREATION_PARAMETERS* out) override {
        return device_.GetCreationParameters(out);
    }
    HRESULT STDMETHODCALLTYPE
    SetCursorProperties(UINT x, UINT y, IDirect3DSurface9* cursor) override {
        return device_.SetCursorProperties(x, y, cursor);
    }
    void STDMETHODCALLTYPE SetCursorPosition(int x, int y,
                                             DWORD flags) override {
        device_.SetCursorPosition(x, y, flags);
    }
    BOOL STDMETHODCALLTYPE ShowCursor(BOOL show) override {
        return std::exchange(cursor_shown_, show);
    }
    HRESULT STDMETHODCALLTYPE CreateAdditionalSwapChain(
        D3DPRESENT_PARAMETERS* p, IDirect3DSwapChain9** out) override {
        return rest().CreateAdditionalSwapChain(p, out);
    }
    HRESULT STDMETHODCALLTYPE GetSwapChain(UINT index,
                                           IDirect3DSwapChain9** out) override {
        if (out == nullptr || index != 0) {
            return D3DERR_INVALIDCALL;
        }
        *out = device_.swap_chain();
        (*out)->AddRef();
        return D3D_OK;
    }
    UINT STDMETHODCALLTYPE GetNumberOfSwapChains() override { return 1; }

    HRESULT STDMETHODCALLTYPE Reset(D3DPRESENT_PARAMETERS* p) override {
        seen_ = {};
        (void)rest();
        relay_shown();
        // A Reset that succeeds has no state block left open when the host
        // is told; a refused one keeps the block and the frame dates.
        recording_ = false;
        const HRESULT result = device_.Reset(p);
        recording_ = device_.recording();
        if (result != D3DERR_INVALIDCALL) {
            first_frame_ = frames_queued_;
        }
        return result;
    }
    HRESULT STDMETHODCALLTYPE Present(const RECT* source, const RECT* dest,
                                      HWND window,
                                      const RGNDATA* dirty) override {
        const auto& options = device_.options();
        // Nothing is shown while the device is lost: neither the overlay nor
        // the frame cap has work.
        if (device_.usable() && options.overlay != nullptr) {
            // The entry before the previous one: always known here, and
            // each one is told once.
            const std::uint32_t since = frames_queued_ - first_frame_;
            options.overlay(
                device_.window_,
                since < 2
                    ? 0
                    : device_.present_ticks_[(frames_queued_ - 2) % 4].load(),
                options.context);
        }
        if (device_.usable() && options.pace != nullptr) {
            options.pace(device_.window_, options.context);
        }
        if (source != nullptr || dest != nullptr || dirty != nullptr ||
            (window != nullptr && window != device_.window_)) {
            // Counted and named once, then presented whole.
            rest().refuse("Present with rectangles or another window");
        }
        queue([](Device& d, const std::byte*) { d.present_queued(); });
        device_.queue_->publish();
        const auto wanted = ++frames_queued_ - kFramesAhead;
        LARGE_INTEGER start{}, end{};
        QueryPerformanceCounter(&start);
        device_.queue_->wait_for(device_.frames_done_, wanted);
        QueryPerformanceCounter(&end);
        ahead_ticks_ += end.QuadPart - start.QuadPart;
        relay_shown();
        if (++frames_counted_ == 256) {
            try {
                census();
            } catch (const std::exception&) {
                frames_counted_ = 0; // no memory for a journal line
            }
        }
        return device_.usable() ? D3D_OK : D3DERR_DEVICELOST;
    }
    HRESULT STDMETHODCALLTYPE GetBackBuffer(UINT swap, UINT index,
                                            D3DBACKBUFFER_TYPE type,
                                            IDirect3DSurface9** out) override {
        // Asked at every frame by the panel, just before Present: the whole
        // frame would be waited for.
        if (out == nullptr || swap != 0 || index != 0 ||
            type != D3DBACKBUFFER_TYPE_MONO) {
            return D3DERR_INVALIDCALL;
        }
        *out = device_.backbuffer_surface();
        (*out)->AddRef();
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE
    GetRasterStatus(UINT swap, D3DRASTER_STATUS* status) override {
        return device_.GetRasterStatus(swap, status);
    }
    HRESULT STDMETHODCALLTYPE SetDialogBoxMode(BOOL enable) override {
        return device_.SetDialogBoxMode(enable);
    }
    void STDMETHODCALLTYPE SetGammaRamp(UINT swap, DWORD flags,
                                        const D3DGAMMARAMP* ramp) override {
        rest().SetGammaRamp(swap, flags, ramp);
    }
    void STDMETHODCALLTYPE GetGammaRamp(UINT swap,
                                        D3DGAMMARAMP* ramp) override {
        rest().GetGammaRamp(swap, ramp);
    }

    HRESULT STDMETHODCALLTYPE CreateTexture(UINT width, UINT height,
                                            UINT levels, DWORD usage,
                                            D3DFORMAT format, D3DPOOL pool,
                                            IDirect3DTexture9** out,
                                            HANDLE* shared) override {
        return rest().CreateTexture(width, height, levels, usage, format, pool,
                                    out, shared);
    }
    HRESULT STDMETHODCALLTYPE CreateVolumeTexture(UINT width, UINT height,
                                                  UINT depth, UINT levels,
                                                  DWORD usage, D3DFORMAT format,
                                                  D3DPOOL pool,
                                                  IDirect3DVolumeTexture9** out,
                                                  HANDLE* shared) override {
        return rest().CreateVolumeTexture(width, height, depth, levels, usage,
                                          format, pool, out, shared);
    }
    HRESULT STDMETHODCALLTYPE CreateCubeTexture(UINT edge, UINT levels,
                                                DWORD usage, D3DFORMAT format,
                                                D3DPOOL pool,
                                                IDirect3DCubeTexture9** out,
                                                HANDLE* shared) override {
        return rest().CreateCubeTexture(edge, levels, usage, format, pool, out,
                                        shared);
    }
    HRESULT STDMETHODCALLTYPE CreateVertexBuffer(UINT length, DWORD usage,
                                                 DWORD fvf, D3DPOOL pool,
                                                 IDirect3DVertexBuffer9** out,
                                                 HANDLE* shared) override {
        return rest().CreateVertexBuffer(length, usage, fvf, pool, out, shared);
    }
    HRESULT STDMETHODCALLTYPE CreateIndexBuffer(UINT length, DWORD usage,
                                                D3DFORMAT format, D3DPOOL pool,
                                                IDirect3DIndexBuffer9** out,
                                                HANDLE* shared) override {
        return rest().CreateIndexBuffer(length, usage, format, pool, out,
                                        shared);
    }
    HRESULT STDMETHODCALLTYPE CreateRenderTarget(UINT width, UINT height,
                                                 D3DFORMAT format,
                                                 D3DMULTISAMPLE_TYPE samples,
                                                 DWORD quality, BOOL lockable,
                                                 IDirect3DSurface9** out,
                                                 HANDLE* shared) override {
        return rest().CreateRenderTarget(width, height, format, samples,
                                         quality, lockable, out, shared);
    }
    HRESULT STDMETHODCALLTYPE CreateDepthStencilSurface(
        UINT width, UINT height, D3DFORMAT format, D3DMULTISAMPLE_TYPE samples,
        DWORD quality, BOOL discard, IDirect3DSurface9** out,
        HANDLE* shared) override {
        return rest().CreateDepthStencilSurface(width, height, format, samples,
                                                quality, discard, out, shared);
    }
    HRESULT STDMETHODCALLTYPE UpdateSurface(IDirect3DSurface9* source,
                                            const RECT* rect,
                                            IDirect3DSurface9* dest,
                                            const POINT* point) override {
        const auto r = copied(rect);
        const auto p = copied(point);
        return queue([=](Device& d, const std::byte*) {
            (void)d.UpdateSurface(source, pointer(r), dest, pointer(p));
        });
    }
    HRESULT STDMETHODCALLTYPE UpdateTexture(
        IDirect3DBaseTexture9* source, IDirect3DBaseTexture9* dest) override {
        return queue([=](Device& d, const std::byte*) {
            (void)d.UpdateTexture(source, dest);
        });
    }
    HRESULT STDMETHODCALLTYPE GetRenderTargetData(
        IDirect3DSurface9* target, IDirect3DSurface9* dest) override {
        return rest().GetRenderTargetData(target, dest);
    }
    HRESULT STDMETHODCALLTYPE
    GetFrontBufferData(UINT swap, IDirect3DSurface9* dest) override {
        return rest().GetFrontBufferData(swap, dest);
    }
    HRESULT STDMETHODCALLTYPE
    StretchRect(IDirect3DSurface9* source, const RECT* source_rect,
                IDirect3DSurface9* dest, const RECT* dest_rect,
                D3DTEXTUREFILTERTYPE filter) override {
        const auto s = copied(source_rect);
        const auto t = copied(dest_rect);
        return queue([=](Device& d, const std::byte*) {
            (void)d.StretchRect(source, pointer(s), dest, pointer(t), filter);
        });
    }
    HRESULT STDMETHODCALLTYPE ColorFill(IDirect3DSurface9* surface,
                                        const RECT* rect,
                                        D3DCOLOR colour) override {
        const auto r = copied(rect);
        return queue([=](Device& d, const std::byte*) {
            (void)d.ColorFill(surface, pointer(r), colour);
        });
    }
    HRESULT STDMETHODCALLTYPE CreateOffscreenPlainSurface(
        UINT width, UINT height, D3DFORMAT format, D3DPOOL pool,
        IDirect3DSurface9** out, HANDLE* shared) override {
        return rest().CreateOffscreenPlainSurface(width, height, format, pool,
                                                  out, shared);
    }
    HRESULT STDMETHODCALLTYPE
    SetRenderTarget(DWORD index, IDirect3DSurface9* surface) override {
        // Refused here as the device would: a surface it does not bind must
        // not be given back later.
        if (index >= seen_.targets.size() ||
            (surface == nullptr && index == 0) ||
            (surface != nullptr && !target_surface(surface))) {
            return D3DERR_INVALIDCALL;
        }
        seen_.targets[index] = {surface, true};
        return queue([=](Device& d, const std::byte*) {
            (void)d.SetRenderTarget(index, surface);
        });
    }
    HRESULT STDMETHODCALLTYPE
    GetRenderTarget(DWORD index, IDirect3DSurface9** out) override {
        if (out == nullptr || index >= seen_.targets.size()) {
            return D3DERR_INVALIDCALL;
        }
        return bound(seen_.targets[index], out, D3DERR_NOTFOUND,
                     [&] { return rest().GetRenderTarget(index, out); });
    }
    HRESULT STDMETHODCALLTYPE
    SetDepthStencilSurface(IDirect3DSurface9* surface) override {
        if (surface != nullptr && !depth_surface(surface)) {
            return D3DERR_INVALIDCALL;
        }
        seen_.depth.set(surface);
        return queue([=](Device& d, const std::byte*) {
            (void)d.SetDepthStencilSurface(surface);
        });
    }
    HRESULT STDMETHODCALLTYPE
    GetDepthStencilSurface(IDirect3DSurface9** out) override {
        return bound(seen_.depth, out, D3DERR_NOTFOUND,
                     [&] { return rest().GetDepthStencilSurface(out); });
    }
    HRESULT STDMETHODCALLTYPE BeginScene() override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE EndScene() override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE Clear(DWORD count, const D3DRECT* rects,
                                    DWORD flags, D3DCOLOR colour, float z,
                                    DWORD stencil) override {
        const std::size_t bytes =
            rects != nullptr ? std::size_t{count} * sizeof(D3DRECT) : 0;
        if ((rects == nullptr) != (count == 0) || !fits(bytes)) {
            return rest().Clear(count, rects, flags, colour, z, stencil);
        }
        return queue(
            [=](Device& d, const std::byte* data) {
                (void)d.Clear(count,
                              count != 0
                                  ? reinterpret_cast<const D3DRECT*>(data)
                                  : nullptr,
                              flags, colour, z, stencil);
            },
            rects, bytes);
    }
    HRESULT STDMETHODCALLTYPE SetTransform(D3DTRANSFORMSTATETYPE state,
                                           const D3DMATRIX* matrix) override {
        if (matrix == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        return queue([state, m = *matrix](Device& d, const std::byte*) {
            (void)d.SetTransform(state, &m);
        });
    }
    HRESULT STDMETHODCALLTYPE GetTransform(D3DTRANSFORMSTATETYPE state,
                                           D3DMATRIX* matrix) override {
        return rest().GetTransform(state, matrix);
    }
    HRESULT STDMETHODCALLTYPE MultiplyTransform(
        D3DTRANSFORMSTATETYPE state, const D3DMATRIX* matrix) override {
        return rest().MultiplyTransform(state, matrix);
    }
    HRESULT STDMETHODCALLTYPE
    SetViewport(const D3DVIEWPORT9* viewport) override {
        if (viewport == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        return queue([v = *viewport](Device& d, const std::byte*) {
            (void)d.SetViewport(&v);
        });
    }
    HRESULT STDMETHODCALLTYPE GetViewport(D3DVIEWPORT9* viewport) override {
        return rest().GetViewport(viewport);
    }
    HRESULT STDMETHODCALLTYPE
    SetMaterial(const D3DMATERIAL9* material) override {
        if (material == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        return queue([m = *material](Device& d, const std::byte*) {
            (void)d.SetMaterial(&m);
        });
    }
    HRESULT STDMETHODCALLTYPE GetMaterial(D3DMATERIAL9* material) override {
        return rest().GetMaterial(material);
    }
    HRESULT STDMETHODCALLTYPE SetLight(DWORD index,
                                       const D3DLIGHT9* light) override {
        if (light == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        return queue([index, l = *light](Device& d, const std::byte*) {
            (void)d.SetLight(index, &l);
        });
    }
    HRESULT STDMETHODCALLTYPE GetLight(DWORD index, D3DLIGHT9* light) override {
        return rest().GetLight(index, light);
    }
    HRESULT STDMETHODCALLTYPE LightEnable(DWORD index, BOOL enable) override {
        return queue([=](Device& d, const std::byte*) {
            (void)d.LightEnable(index, enable);
        });
    }
    HRESULT STDMETHODCALLTYPE GetLightEnable(DWORD index,
                                             BOOL* enable) override {
        return rest().GetLightEnable(index, enable);
    }
    HRESULT STDMETHODCALLTYPE SetClipPlane(DWORD index,
                                           const float* plane) override {
        if (plane == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        std::array<float, 4> p{};
        std::copy_n(plane, 4, p.begin());
        return queue([=](Device& d, const std::byte*) {
            (void)d.SetClipPlane(index, p.data());
        });
    }
    HRESULT STDMETHODCALLTYPE GetClipPlane(DWORD index, float* plane) override {
        return rest().GetClipPlane(index, plane);
    }
    HRESULT STDMETHODCALLTYPE SetRenderState(D3DRENDERSTATETYPE state,
                                             DWORD value) override {
        note(at(seen_.render, state), value);
        return queue([=](Device& d, const std::byte*) {
            (void)d.SetRenderState(state, value);
        });
    }
    HRESULT STDMETHODCALLTYPE GetRenderState(D3DRENDERSTATETYPE state,
                                             DWORD* value) override {
        return value_of(at(seen_.render, state), value,
                        [&] { return rest().GetRenderState(state, value); });
    }
    HRESULT STDMETHODCALLTYPE CreateStateBlock(
        D3DSTATEBLOCKTYPE type, IDirect3DStateBlock9** out) override {
        return rest().CreateStateBlock(type, out);
    }
    HRESULT STDMETHODCALLTYPE BeginStateBlock() override {
        const HRESULT result = rest().BeginStateBlock();
        recording_ = recording_ || result == D3D_OK;
        return result;
    }
    HRESULT STDMETHODCALLTYPE
    EndStateBlock(IDirect3DStateBlock9** out) override {
        const HRESULT result = rest().EndStateBlock(out);
        recording_ = recording_ && result != D3D_OK;
        return result;
    }
    HRESULT STDMETHODCALLTYPE
    SetClipStatus(const D3DCLIPSTATUS9* status) override {
        return device_.SetClipStatus(status);
    }
    HRESULT STDMETHODCALLTYPE GetClipStatus(D3DCLIPSTATUS9* status) override {
        return device_.GetClipStatus(status);
    }
    HRESULT STDMETHODCALLTYPE GetTexture(DWORD stage,
                                         IDirect3DBaseTexture9** out) override {
        if (stage >= seen_.textures.size()) {
            return rest().GetTexture(stage, out);
        }
        return bound(seen_.textures[stage], out, D3D_OK,
                     [&] { return rest().GetTexture(stage, out); });
    }
    HRESULT STDMETHODCALLTYPE
    SetTexture(DWORD stage, IDirect3DBaseTexture9* texture) override {
        note(at(seen_.textures, stage), texture);
        return queue([=](Device& d, const std::byte*) {
            (void)d.SetTexture(stage, texture);
        });
    }
    HRESULT STDMETHODCALLTYPE GetTextureStageState(
        DWORD stage, D3DTEXTURESTAGESTATETYPE type, DWORD* value) override {
        return value_of(
            stage < seen_.stages.size() ? at(seen_.stages[stage], type)
                                        : nullptr,
            value,
            [&] { return rest().GetTextureStageState(stage, type, value); });
    }
    HRESULT STDMETHODCALLTYPE SetTextureStageState(
        DWORD stage, D3DTEXTURESTAGESTATETYPE type, DWORD value) override {
        if (stage < seen_.stages.size()) {
            note(at(seen_.stages[stage], type), value);
        }
        return queue([=](Device& d, const std::byte*) {
            (void)d.SetTextureStageState(stage, type, value);
        });
    }
    HRESULT STDMETHODCALLTYPE GetSamplerState(DWORD sampler,
                                              D3DSAMPLERSTATETYPE type,
                                              DWORD* value) override {
        return value_of(
            sampler < seen_.samplers.size() ? at(seen_.samplers[sampler], type)
                                            : nullptr,
            value,
            [&] { return rest().GetSamplerState(sampler, type, value); });
    }
    HRESULT STDMETHODCALLTYPE SetSamplerState(DWORD sampler,
                                              D3DSAMPLERSTATETYPE type,
                                              DWORD value) override {
        if (sampler < seen_.samplers.size()) {
            note(at(seen_.samplers[sampler], type), value);
        }
        return queue([=](Device& d, const std::byte*) {
            (void)d.SetSamplerState(sampler, type, value);
        });
    }
    HRESULT STDMETHODCALLTYPE ValidateDevice(DWORD* passes) override {
        return rest().ValidateDevice(passes);
    }
    HRESULT STDMETHODCALLTYPE
    SetPaletteEntries(UINT number, const PALETTEENTRY* entries) override {
        return rest().SetPaletteEntries(number, entries);
    }
    HRESULT STDMETHODCALLTYPE
    GetPaletteEntries(UINT number, PALETTEENTRY* entries) override {
        return rest().GetPaletteEntries(number, entries);
    }
    HRESULT STDMETHODCALLTYPE SetCurrentTexturePalette(UINT number) override {
        return rest().SetCurrentTexturePalette(number);
    }
    HRESULT STDMETHODCALLTYPE GetCurrentTexturePalette(UINT* number) override {
        return rest().GetCurrentTexturePalette(number);
    }
    HRESULT STDMETHODCALLTYPE SetScissorRect(const RECT* rect) override {
        if (rect == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        return queue([r = *rect](Device& d, const std::byte*) {
            (void)d.SetScissorRect(&r);
        });
    }
    HRESULT STDMETHODCALLTYPE GetScissorRect(RECT* rect) override {
        return rest().GetScissorRect(rect);
    }
    HRESULT STDMETHODCALLTYPE SetSoftwareVertexProcessing(BOOL on) override {
        return rest().SetSoftwareVertexProcessing(on);
    }
    BOOL STDMETHODCALLTYPE GetSoftwareVertexProcessing() override {
        return rest().GetSoftwareVertexProcessing();
    }
    HRESULT STDMETHODCALLTYPE SetNPatchMode(float segments) override {
        return segments == 0.0F ? D3D_OK : rest().SetNPatchMode(segments);
    }
    float STDMETHODCALLTYPE GetNPatchMode() override { return 0.0F; }

    HRESULT STDMETHODCALLTYPE DrawPrimitive(D3DPRIMITIVETYPE type, UINT start,
                                            UINT primitives) override {
        return queue([=](Device& d, const std::byte*) {
            (void)d.DrawPrimitive(type, start, primitives);
        });
    }
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitive(D3DPRIMITIVETYPE type,
                                                   INT base_vertex,
                                                   UINT min_index,
                                                   UINT vertices, UINT start,
                                                   UINT primitives) override {
        return queue([=](Device& d, const std::byte*) {
            (void)d.DrawIndexedPrimitive(type, base_vertex, min_index, vertices,
                                         start, primitives);
        });
    }
    HRESULT STDMETHODCALLTYPE DrawPrimitiveUP(D3DPRIMITIVETYPE type,
                                              UINT primitives, const void* data,
                                              UINT stride) override {
        seen_.streams[0] = {}; // D3D9: unbound by the draw
        seen_.indices = {};
        const auto shape = draw_shape(type, primitives);
        const std::uint64_t bytes =
            shape ? std::uint64_t{shape->vertices} * stride : 0;
        if (data == nullptr || bytes == 0 || !fits(bytes)) {
            return rest().DrawPrimitiveUP(type, primitives, data, stride);
        }
        return queue(
            [=](Device& d, const std::byte* copy) {
                (void)d.DrawPrimitiveUP(type, primitives, copy, stride);
            },
            data, static_cast<std::size_t>(bytes));
    }
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveUP(
        D3DPRIMITIVETYPE type, UINT min_index, UINT vertices, UINT primitives,
        const void* indices, D3DFORMAT index_format, const void* data,
        UINT stride) override {
        seen_.streams[0] = {}; // D3D9: unbound by the draw
        seen_.indices = {};
        const auto shape = draw_shape(type, primitives);
        const std::uint64_t index_bytes =
            shape ? std::uint64_t{shape->vertices} *
                        (index_format == D3DFMT_INDEX32 ? 4 : 2)
                  : 0;
        // The vertices named by the indices start at `min_index`.
        const std::uint64_t first = std::uint64_t{min_index} * stride;
        const std::uint64_t vertex_bytes = std::uint64_t{vertices} * stride;
        const std::uint64_t place = (index_bytes + 15) & ~std::uint64_t{15};
        if (indices == nullptr || data == nullptr || index_bytes == 0 ||
            vertex_bytes == 0 || !fits(place + first + vertex_bytes)) {
            return rest().DrawIndexedPrimitiveUP(type, min_index, vertices,
                                                 primitives, indices,
                                                 index_format, data, stride);
        }
        const auto offset = static_cast<std::size_t>(place);
        std::byte* const at = push(
            [=](Device& d, const std::byte* copy) {
                (void)d.DrawIndexedPrimitiveUP(type, min_index, vertices,
                                               primitives, copy, index_format,
                                               copy + offset, stride);
            },
            static_cast<std::size_t>(place + first + vertex_bytes));
        std::memcpy(at, indices, static_cast<std::size_t>(index_bytes));
        std::memcpy(at + offset + first,
                    static_cast<const std::byte*>(data) + first,
                    static_cast<std::size_t>(vertex_bytes));
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE ProcessVertices(
        UINT source, UINT dest, UINT count, IDirect3DVertexBuffer9* buffer,
        IDirect3DVertexDeclaration9* declaration, DWORD flags) override {
        return rest().ProcessVertices(source, dest, count, buffer, declaration,
                                      flags);
    }
    HRESULT STDMETHODCALLTYPE
    CreateVertexDeclaration(const D3DVERTEXELEMENT9* elements,
                            IDirect3DVertexDeclaration9** out) override {
        return rest().CreateVertexDeclaration(elements, out);
    }
    HRESULT STDMETHODCALLTYPE
    SetVertexDeclaration(IDirect3DVertexDeclaration9* declaration) override {
        note(&seen_.declaration, declaration);
        note(&seen_.fvf, DWORD{0});
        return queue([=](Device& d, const std::byte*) {
            (void)d.SetVertexDeclaration(declaration);
        });
    }
    HRESULT STDMETHODCALLTYPE
    GetVertexDeclaration(IDirect3DVertexDeclaration9** out) override {
        return bound(seen_.declaration, out, D3D_OK,
                     [&] { return rest().GetVertexDeclaration(out); });
    }
    HRESULT STDMETHODCALLTYPE SetFVF(DWORD fvf) override {
        note(&seen_.fvf, fvf);
        if (fvf != 0 && !recording_) {
            seen_.declaration = {}; // the one the device makes
        }
        return queue([=](Device& d, const std::byte*) { (void)d.SetFVF(fvf); });
    }
    HRESULT STDMETHODCALLTYPE GetFVF(DWORD* fvf) override {
        return value_of(&seen_.fvf, fvf, [&] { return rest().GetFVF(fvf); });
    }
    HRESULT STDMETHODCALLTYPE CreateVertexShader(
        const DWORD* function, IDirect3DVertexShader9** out) override {
        return rest().CreateVertexShader(function, out);
    }
    HRESULT STDMETHODCALLTYPE
    SetVertexShader(IDirect3DVertexShader9* shader) override {
        note(&seen_.vertex_shader, shader);
        return queue([=](Device& d, const std::byte*) {
            (void)d.SetVertexShader(shader);
        });
    }
    HRESULT STDMETHODCALLTYPE
    GetVertexShader(IDirect3DVertexShader9** out) override {
        return bound(seen_.vertex_shader, out, D3D_OK,
                     [&] { return rest().GetVertexShader(out); });
    }
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantF(UINT start,
                                                       const float* data,
                                                       UINT count) override {
        return constants<&Device::SetVertexShaderConstantF>(start, data, count,
                                                            4);
    }
    HRESULT STDMETHODCALLTYPE GetVertexShaderConstantF(UINT start, float* data,
                                                       UINT count) override {
        return rest().GetVertexShaderConstantF(start, data, count);
    }
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantI(UINT start,
                                                       const int* data,
                                                       UINT count) override {
        return constants<&Device::SetVertexShaderConstantI>(start, data, count,
                                                            4);
    }
    HRESULT STDMETHODCALLTYPE GetVertexShaderConstantI(UINT start, int* data,
                                                       UINT count) override {
        return rest().GetVertexShaderConstantI(start, data, count);
    }
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantB(UINT start,
                                                       const BOOL* data,
                                                       UINT count) override {
        return constants<&Device::SetVertexShaderConstantB>(start, data, count,
                                                            1);
    }
    HRESULT STDMETHODCALLTYPE GetVertexShaderConstantB(UINT start, BOOL* data,
                                                       UINT count) override {
        return rest().GetVertexShaderConstantB(start, data, count);
    }
    HRESULT STDMETHODCALLTYPE SetStreamSource(UINT stream,
                                              IDirect3DVertexBuffer9* buffer,
                                              UINT offset,
                                              UINT stride) override {
        if (auto* const kept = at(seen_.streams, stream); kept && !recording_) {
            // Without a buffer, what the device keeps is its own affair.
            *kept = {{buffer, offset, stride}, buffer != nullptr};
        }
        return queue([=](Device& d, const std::byte*) {
            (void)d.SetStreamSource(stream, buffer, offset, stride);
        });
    }
    HRESULT STDMETHODCALLTYPE GetStreamSource(UINT stream,
                                              IDirect3DVertexBuffer9** buffer,
                                              UINT* offset,
                                              UINT* stride) override {
        auto* const kept = at(seen_.streams, stream);
        if (kept == nullptr || buffer == nullptr || offset == nullptr ||
            stride == nullptr || recording_ || !kept->known) {
            const HRESULT result =
                rest().GetStreamSource(stream, buffer, offset, stride);
            if (result == D3D_OK && kept != nullptr && !recording_) {
                kept->set({*buffer, *offset, *stride});
            }
            return result;
        }
        *buffer = kept->value.buffer;
        if (*buffer != nullptr) {
            (*buffer)->AddRef();
        }
        *offset = kept->value.offset;
        *stride = kept->value.stride;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetStreamSourceFreq(UINT stream,
                                                  UINT setting) override {
        if (auto* const kept = at(seen_.frequencies, stream); kept) {
            *kept = {}; // some settings are refused: read when asked
        }
        return queue([=](Device& d, const std::byte*) {
            (void)d.SetStreamSourceFreq(stream, setting);
        });
    }
    HRESULT STDMETHODCALLTYPE GetStreamSourceFreq(UINT stream,
                                                  UINT* setting) override {
        return value_of(at(seen_.frequencies, stream), setting, [&] {
            return rest().GetStreamSourceFreq(stream, setting);
        });
    }
    HRESULT STDMETHODCALLTYPE
    SetIndices(IDirect3DIndexBuffer9* buffer) override {
        note(&seen_.indices, buffer);
        return queue(
            [=](Device& d, const std::byte*) { (void)d.SetIndices(buffer); });
    }
    HRESULT STDMETHODCALLTYPE GetIndices(IDirect3DIndexBuffer9** out) override {
        return bound(seen_.indices, out, D3D_OK,
                     [&] { return rest().GetIndices(out); });
    }
    HRESULT STDMETHODCALLTYPE CreatePixelShader(
        const DWORD* function, IDirect3DPixelShader9** out) override {
        return rest().CreatePixelShader(function, out);
    }
    HRESULT STDMETHODCALLTYPE
    SetPixelShader(IDirect3DPixelShader9* shader) override {
        note(&seen_.pixel_shader, shader);
        return queue([=](Device& d, const std::byte*) {
            (void)d.SetPixelShader(shader);
        });
    }
    HRESULT STDMETHODCALLTYPE
    GetPixelShader(IDirect3DPixelShader9** out) override {
        return bound(seen_.pixel_shader, out, D3D_OK,
                     [&] { return rest().GetPixelShader(out); });
    }
    HRESULT STDMETHODCALLTYPE SetPixelShaderConstantF(UINT start,
                                                      const float* data,
                                                      UINT count) override {
        return constants<&Device::SetPixelShaderConstantF>(start, data, count,
                                                           4);
    }
    HRESULT STDMETHODCALLTYPE GetPixelShaderConstantF(UINT start, float* data,
                                                      UINT count) override {
        return rest().GetPixelShaderConstantF(start, data, count);
    }
    HRESULT STDMETHODCALLTYPE SetPixelShaderConstantI(UINT start,
                                                      const int* data,
                                                      UINT count) override {
        return constants<&Device::SetPixelShaderConstantI>(start, data, count,
                                                           4);
    }
    HRESULT STDMETHODCALLTYPE GetPixelShaderConstantI(UINT start, int* data,
                                                      UINT count) override {
        return rest().GetPixelShaderConstantI(start, data, count);
    }
    HRESULT STDMETHODCALLTYPE SetPixelShaderConstantB(UINT start,
                                                      const BOOL* data,
                                                      UINT count) override {
        return constants<&Device::SetPixelShaderConstantB>(start, data, count,
                                                           1);
    }
    HRESULT STDMETHODCALLTYPE GetPixelShaderConstantB(UINT start, BOOL* data,
                                                      UINT count) override {
        return rest().GetPixelShaderConstantB(start, data, count);
    }
    HRESULT STDMETHODCALLTYPE
    DrawRectPatch(UINT handle, const float* segments,
                  const D3DRECTPATCH_INFO* info) override {
        return rest().DrawRectPatch(handle, segments, info);
    }
    HRESULT STDMETHODCALLTYPE
    DrawTriPatch(UINT handle, const float* segments,
                 const D3DTRIPATCH_INFO* info) override {
        return rest().DrawTriPatch(handle, segments, info);
    }
    HRESULT STDMETHODCALLTYPE DeletePatch(UINT handle) override {
        return rest().DeletePatch(handle);
    }
    HRESULT STDMETHODCALLTYPE CreateQuery(D3DQUERYTYPE type,
                                          IDirect3DQuery9** out) override {
        return rest().CreateQuery(type, out);
    }

    [[nodiscard]] FrontState& seen() { return seen_; }
    [[nodiscard]] bool recording() const { return recording_; }

  private:
    // What the device asks of a target: nothing of it changes in the life of
    // the surface.
    static bool target_surface(IDirect3DSurface9* surface) {
        const auto* const s = find_object<Surface>(surface, Kind::surface);
        return s != nullptr && !s->image()->cpu_only() &&
               !s->image()->is_depth() &&
               (s->backbuffer() ||
                (s->image()->usage & D3DUSAGE_RENDERTARGET) != 0);
    }
    static bool depth_surface(IDirect3DSurface9* surface) {
        const auto* const s = find_object<Surface>(surface, Kind::surface);
        return s != nullptr && s->image()->is_depth();
    }
    template <class T, std::size_t N>
    static Known<T>* at(std::array<Known<T>, N>& values, std::size_t index) {
        return index < N ? &values[index] : nullptr;
    }
    // While a block is recorded, the Set methods change no state.
    template <class T> void note(Known<T>* kept, const T& value) {
        if (kept != nullptr && !recording_) {
            kept->set(value);
        }
    }
    template <class T, class Read>
    HRESULT value_of(Known<T>* kept, T* out, const Read& read) {
        if (kept == nullptr || out == nullptr || recording_) {
            return read();
        }
        if (!kept->known) {
            const HRESULT result = read();
            if (result == D3D_OK) {
                kept->set(*out);
            }
            return result;
        }
        *out = kept->value;
        return D3D_OK;
    }
    // Bound objects: alive as long as the device binds them.
    template <class T, class Read>
    HRESULT bound(Known<T*>& kept, T** out, HRESULT none, const Read& read) {
        if (out == nullptr || !kept.known) {
            const HRESULT result = read();
            if (out != nullptr && (result == D3D_OK || result == none)) {
                kept.set(result == D3D_OK ? *out : nullptr);
            }
            return result;
        }
        *out = kept.value;
        if (*out == nullptr) {
            return none;
        }
        (*out)->AddRef();
        return D3D_OK;
    }
    // The host's frame policies, on the thread they always had.
    void relay_shown() {
        const auto& options = device_.options();
        const auto shown = device_.frames_shown_.load();
        for (; frames_presented_ != shown; ++frames_presented_) {
            const bool first = device_.first_shown_.exchange(false);
            if (options.presented != nullptr) {
                options.presented(first, options.context);
            }
        }
    }
    // The device, its rendering thread at rest.
    Device& rest(const char* from = __builtin_FUNCTION()) {
        device_.settle(from);
        return device_;
    }
    template <class Call> std::byte* push(const Call& call, std::size_t bytes) {
        return device_.queue_->push(
            [call](void* context, std::byte* data) {
                call(*static_cast<Device*>(context), data);
            },
            bytes);
    }
    template <class Call>
    HRESULT queue(const Call& call, const void* data = nullptr,
                  std::size_t bytes = 0) {
        std::byte* const at = push(call, bytes);
        if (at != nullptr) {
            std::memcpy(at, data, bytes);
        }
        return D3D_OK;
    }
    [[nodiscard]] bool fits(std::uint64_t bytes) const {
        return bytes + 256 <= device_.queue_->largest();
    }
    template <auto Method, class T>
    HRESULT constants(UINT start, const T* data, UINT count, UINT width) {
        const std::uint64_t bytes = std::uint64_t{count} * width * sizeof(T);
        if (data == nullptr || bytes == 0 || !fits(bytes)) {
            return (rest().*Method)(start, data, count);
        }
        return queue(
            [=](Device& d, const std::byte* copy) {
                (void)(d.*Method)(start, reinterpret_cast<const T*>(copy),
                                  count);
            },
            data, static_cast<std::size_t>(bytes));
    }
    template <class T> struct Copy {
        T value;
        bool present;
    };
    template <class T> static Copy<T> copied(const T* value) {
        return value != nullptr ? Copy<T>{*value, true} : Copy<T>{T{}, false};
    }
    template <class T> static const T* pointer(const Copy<T>& copy) {
        return copy.present ? &copy.value : nullptr;
    }

    // One journal line every 256 frames: what the application still waits
    // for, by method, the longest first: Name=waits/microseconds.
    void census() {
        std::vector<std::pair<std::string_view, Device::Settles>> most;
        std::uint32_t settles = 0;
        for (const auto& [name, one] : device_.settles_) {
            most.emplace_back(name, one);
            settles += one.count;
        }
        std::ranges::sort(most, std::greater{},
                          [](const auto& one) { return one.second.ticks; });
        const auto us = [this](std::int64_t ticks) {
            return ticks * 1'000'000 / frequency_.QuadPart;
        };
        const auto& queue = *device_.queue_;
        std::string line = std::format(
            "frames={} calls={} kib={} full={} ahead_us={} settles={} "
            "settle_us={}",
            frames_counted_, queue.calls() - calls_,
            (queue.bytes() - bytes_) >> 10, queue.full() - full_,
            us(ahead_ticks_), settles, us(device_.settle_ticks_));
        if (queue.thrown() != 0) {
            line += std::format(" thrown={}", queue.thrown());
        }
        for (std::size_t i = 0; i < most.size() && i < 6; ++i) {
            // "HRESULT __stdcall ...::Name(...)": the name alone.
            std::string_view name = most[i].first;
            name = name.substr(0, name.find('('));
            const auto colon = name.rfind("::", name.size());
            const auto before = colon == std::string_view::npos || colon == 0
                                    ? std::string_view::npos
                                    : name.rfind("::", colon - 1);
            if (before != std::string_view::npos) {
                name.remove_prefix(before + 2);
            }
            line += std::format(" {}={}/{}", name, most[i].second.count,
                                us(most[i].second.ticks));
        }
        device_.log("d3d12-direct-thread", line);
        device_.settles_.clear();
        device_.settle_ticks_ = 0;
        ahead_ticks_ = 0;
        frames_counted_ = 0;
        calls_ = queue.calls();
        bytes_ = queue.bytes();
        full_ = queue.full();
    }

    Device& device_;
    LARGE_INTEGER frequency_{};
    BOOL cursor_shown_ = FALSE;
    bool recording_ = false;
    FrontState seen_;
    std::uint32_t frames_queued_ = 0;
    std::uint32_t first_frame_ = 0; // since creation or the last Reset
    std::uint32_t frames_presented_ = 0;
    std::uint32_t frames_counted_ = 0;
    std::int64_t ahead_ticks_ = 0;
    std::uint64_t calls_ = 0;
    std::uint64_t bytes_ = 0;
    std::uint64_t full_ = 0;
};

std::unique_ptr<FrontState> front_captured(Device& device) {
    // Null without memory: the state is then unknown, and asked for.
    return std::unique_ptr<FrontState>(new (std::nothrow) FrontState(
        static_cast<ThreadedDevice*>(device.shown())->seen()));
}
bool front_recording(Device& device) {
    return static_cast<ThreadedDevice*>(device.shown())->recording();
}
void front_applied(Device& device, const FrontState* seen) {
    auto& now = static_cast<ThreadedDevice*>(device.shown())->seen();
    // The targets are no part of a state block.
    const auto targets = now.targets;
    const auto depth = now.depth;
    now = seen != nullptr ? *seen : FrontState{};
    now.targets = targets;
    now.depth = depth;
}

void ThreadedDeviceDeleter::operator()(ThreadedDevice* front) const {
    delete front;
}

IDirect3DDevice9* Device::shown() {
    return front_ ? static_cast<IDirect3DDevice9*>(front_.get()) : this;
}

bool Device::start_rendering_thread() {
    if (!options_.render_thread || multithreaded_) {
        return false;
    }
    try {
        front_.reset(new ThreadedDevice(*this));
        queue_ = std::make_unique<CallQueue>(kQueueBytes, this);
    } catch (...) {
        front_.reset();
        return false; // one thread, as without the option
    }
    return true;
}
