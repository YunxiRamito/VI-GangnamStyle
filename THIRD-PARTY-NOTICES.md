# Third-Party Notices

`VI-GangnamStyle` is licensed under **MITNC-1.1** (`LICENSE`), while incorporating or adapting the following third-party open-source components under their original permissive licenses:

---

## 1. VI Emotes (`skicarver522/VI-Emotes`)

- **Source**: https://github.com/skicarver522/VI-Emotes
- **Components used / adapted**:
  - `third_party/vi_emotes/pose_core.hpp` (`.vian` clip parser & skeletal retargeting math)
  - GTA VI 1.0.2.1 skeleton pose pipeline hook research (`eval_pose`, `fast_pose_job`, `cloth_job`, `crmtMotionTree::Evaluate`, spatial ped grid, pause state flags)
  - Extracted Gangnam Style dance animation & preview assets (`gangnamstyle.vian`, `gangnamstyle_move.vian`, `loop.wav`, `icon.png`)
- **License**: MIT License

```text
MIT License

Copyright (c) 2026 VI Emotes Contributors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

---

## 2. MinHook (`TsudaKageyu/minhook`)

- **Source**: https://github.com/TsudaKageyu/minhook (vendored in `third_party/minhook/`)
- **License**: BSD 2-Clause License

```text
MinHook - The Minimalistic API Hooking Library for x64/x86
Copyright (C) 2009-2017 Tsuda Kageyu.
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:

 1. Redistributions of source code must retain the above copyright
    notice, this list of conditions and the following disclaimer.
 2. Redistributions in binary form must reproduce the above copyright
    notice, this list of conditions and the following disclaimer in the
    documentation and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED
TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER
OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

---

## 3. California Gurls (Friday the 13th Meme Dance) Addon Assets

- **Original Motion**: IllFonic (*Friday the 13th: The Game*)
- **Music**: Katy Perry — *California Gurls*
- **MMD VMD Conversion**: JohnyL (`@johnwithlenon`, `CaliforniaGurls_Friday13thMemeDance_VMD_JL_v4.0`)
- **Usage Terms**: Non-commercial fan mod use only, preserving attribution per the VMD author's readme.

---

## 4. Specialist (Never End ver.) Addon Assets

- **Original Animation & Music**: Atlus (*Persona 4: Dancing All Night* — *Specialist*)
- **MMD Motion Convert**: MrPolarBear
- **Facials, IK Motion & Camera**: Seto
- **Usage Terms**: Non-commercial fan mod use only; not for R-18 works or slandering any person or company.

---

## 5. 酒醉的蝴蝶 (Drunken Butterfly) Addon Assets

- **Original Motion / Facials / Camera**: 【动作 / 表情 / 镜头】**兰若_Ruo**（配布视频：https://www.bilibili.com/video/BV1wC4y1h7fs ）
- **Usage Terms**: Retargeted and converted into GTA VI VIAN v4 format (no redistribution of original unmodified `.vmd`); non-commercial, non-R-18 fan mod use only per the author's terms.

---

## 6. 热爱105°C的你 (Super Idol 105°C) Addon Assets

- **MMD Motion Author**: **岚FL**（B站：https://space.bilibili.com/16235896 ，配布预览：https://www.bilibili.com/video/BV1qq4y1M7Ju/ ）
- **Reference / Original Choreography**: https://www.bilibili.com/video/BV1dw411d7Ea / https://www.bilibili.com/video/BV1FK4y1V7wS
- **Usage Terms**: Retargeted and converted into GTA VI VIAN v4 format (no redistribution of original `.vmd`); non-commercial, non-violent/non-NSFW fan mod use only.

---

## 7. 肃圣!! 萝莉神镇魂曲☆ (Loli God Requiem) Addon Assets

- **MMD Motion Author**: **Sika**
- **Music**: しぐれうい — *粛聖!! ロリ神レクイエム☆*
- **Usage Terms**: Non-commercial fan mod use only, preserving author attribution per the readme.

---

## 8. Reverse-Engineering References

- **VISE** (`letilav0/VISE`, MIT License) — GTA VI 1.0.2.1 entity pool & native ABI documentation.
- **ViceHook** (`0x000NULL/vicehook`, MIT License) — Port-agnostic PE CodeView PDB game image identification & native RVA tables.

---

## 9. 严苛的训练几乎要了我的命 (hardtraining)

- **Motion**: Mark drill sequence reconstructed and timed for the dance pack from maintainer-provided training and instruction clips.
- **Music**: 《幻昼 DJ》, a loop edit of the recording supplied by the maintainer. Distribution permission confirmed by the maintainer for this workshop release.
