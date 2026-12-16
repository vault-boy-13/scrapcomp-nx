    if (scrap_native_skinning) {
        ScrapSkinResult skin;
        uint32_t count = scrap_skin_vertex((const uint8_t *)(uintptr_t)g_xbox_mem_offset,
                                           esp, ecx, edx, MEM8(esp + 0x12) != 0, &skin);
        if (count) {
            MEMF(esp + 0x34) = skin.position[0];
            MEMF(esp + 0x38) = skin.position[1];
            MEMF(esp + 0x3c) = skin.position[2];
            xmm0 = XMM_SCALAR(skin.weight);
            xmm1 = XMM_SCALAR(skin.normal[0]);
            xmm2 = XMM_SCALAR(skin.normal[1]);
            xmm3 = XMM_SCALAR(skin.normal[2]);
            xmm6 = XMM_SCALAR(skin.xmm6);
            xmm7 = XMM_SCALAR(skin.xmm7);
            eax = esi = count;
            goto loc_0024290E;
        }
    }
