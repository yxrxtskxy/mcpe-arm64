package com.zettabridge.launcher;

import android.util.Log;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.ByteOrder;
import java.nio.MappedByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;

/**
 * This game's own fixes to libminecraftpe.so, applied after every import of the bundled APK. A
 * fix names a function by its dynamic symbol and changes it only when the function's bytes are
 * exactly the ones it was written against; otherwise the library stays as it is and the game
 * behaves as it did before.
 */
final class GamePatches {
    private static final String TAG = "mcpe-arm64";
    private static final String LIBRARY = "libminecraftpe.so";

    // Custom skins. "Choose New Skin" first asks for storage permission, because the game then
    // opened the picked image by its path, and picks only once the permission is granted. The
    // launcher hands the game a private copy of the image (ImagePickActivity), so the permission
    // is not needed; and asking for it would now open the "All files access" settings page
    // (StorageAccessActivity) on every pick. So MinecraftScreenModel::pickCustomSkin queues the
    // pick on the main thread directly: AppPlatform::queueForMainThread (vtable 0x120) in place of
    // openStoragePermissionRequest (vtable 0xa0), with the same std::function. The storage
    // location and imports still ask.
    private static final String SKIN_FUNCTION =
            "_ZNK20MinecraftScreenModel14pickCustomSkinESt8functionIFvN14SkinRepository20PickCustomSkinResultEEE";
    // From the function's start through the call:
    //   +0x00 push.w {r4-r9, lr}; ...; blx AppPlatform::singleton; mov r4, r0
    //   +0x16 ldr.w r8, [r0, #0xa0]      openStoragePermissionRequest(reason, std::function<void()>)
    //   ...   builds the std::function at sp+0x14
    //   +0x66 add r2, sp, #0x14; mov r0, r4
    //   +0x6a movs r1, #0                 reason 0, custom skin
    //   +0x6c blx r8
    private static final byte[] SKIN_ORIGINAL = hex(
            "2de9f04389b00e4605464ef752e40446"
            + "4ff000092068d0f8a080cdf80890b368"
            + "43b16846314602229847f7680397b668"
            + "029600e00026ed680495cdf81c901420"
            + "4ef782e3dff88cc0dde90031224afc44"
            + "c0e90031002102917a44c0e902670561"
            + "0590cde9072c05aa20460021c047");
    private static final Edit[] SKIN_EDITS = {
        new Edit(0x16, hex("d0f82081")),  // ldr.w r8, [r0, #0x120]   queueForMainThread(std::function<void()>)
        new Edit(0x6a, hex("1146")),      // mov r1, r2                 the std::function
    };

    // Frame time. Timer::advanceTime moves the game on by what a clock in whole milliseconds, read at
    // whatever moment the CPU gets there, says has passed since the last frame. The display shows the
    // frames exactly one refresh apart, so the camera moved by too much or too little in most frames,
    // and walking jittered at any frame rate, on the phones the game was made for too. The time now
    // comes from the runtime's frame clock (core/include/zb/frame_clock.h). From +0x24, r0 holding
    // the clock's reading, over a correction between two clocks that are the same clock here:
    //   vmov s0, r0; ldr r2, [r4, #0x18]; mov r1, r4; strd r0, r0, [r4, #0x18]
    //   svc #0x60                          r0 = the seconds to advance by
    //   b +0x7e                            the rest of the function
    //   +0x96 vmov s2, r0                 in place of this reading less the last one
    private static final String TIMER_FUNCTION = "_ZN5Timer11advanceTimeEv";
    private static final byte[] TIMER_ORIGINAL = hex(
            "10b50446606a00280adb1fbf01216160"
            + "0138606218bf10bd0020c4e9010010bd"
            + "61f6f6c0a169411ab1f57a7f20dde269"
            + "b7ee001a821a00ee102ab8eec00a08bf"
            + "012102ee101ab8eec22a08bfb0ee410a"
            + "94ed081a82ee000a30ee410a9fed292a"
            + "20ee020a30ee010a84ed080ac4e90600"
            + "00ee100ab1f1ff3fd8bfc4e906009fed"
            + "221ab8eec00a94ed082ab7ee003a20ee"
            + "010a94ed051a30ee411a");
    private static final Edit[] TIMER_EDITS = {
        new Edit(0x24, hex("00ee100aa2692146c4e9060060df24e0")),
        new Edit(0x96, hex("01ee100a")),
    };

    // A real mouse. The game has the code for one, from its Windows version, and calls the platform's
    // hideMousePointer when it takes the mouse to look around and showMousePointer when a menu
    // opens; both are empty on Android, a `bx lr` each. They now tell the runtime, which returns to
    // the caller itself (core/include/zb/mouse_input.h):
    //   +0x00 svc #0x61                   hideMousePointer
    //   +0x02 svc #0x62                   showMousePointer
    // On the first switch from the mouse to touch or a gamepad the game also hides the pointer once
    // for good, menu or not, to take the focus from it. getPointerFocus says it already has:
    //   +0x04 movs r0, #1; (bx lr)
    // The bytes that must match go on over the next, equally small functions.
    private static final String POINTER_FUNCTION = "_ZN11AppPlatform16hideMousePointerEv";
    private static final byte[] POINTER_ORIGINAL = hex("70477047007970470171704770470000014878447047");
    private static final Edit[] POINTER_EDITS = {
        new Edit(0x00, hex("61df62df0120")),
    };

    // The wheel turned one way only. A step is a char, negative for down, and the compiler for ARM,
    // where char has no sign, dropped the branch for negative ones: every step selected the slot to
    // the left. In MouseMapper::tick, with the step in r4:
    //   +0xbc cmp r4, #0x80; ldr r0, [sp, #8]; it hs; addhs r0, #0xc
    //         ldrd r5, r6, [r0, #0x30]    the actions for up, or for down 0xc further on
    //         ldr r7, [sp, #0xc]; b +0xd8  the loop's test, in place of the one before the loop
    //   +0xdc ldrsb.w r4, [r11, #9]       with its sign, for menus
    //   +0x1a8 vcvt.f32.s32 s0, s0
    private static final String WHEEL_FUNCTION = "_ZN11MouseMapper4tickER15InputEventQueue";
    private static final byte[] WHEEL_ORIGINAL = hex(
            "2de9f04f81b02ded048b84b00d46064600248cf498cd012840f0e0809fed738a"
            + "9fed739acde9026524e000281cbf0568002d00f0cd806868b04240f0c9800220"
            + "b5f9081000904ff0ff30e2b2012a019018bf0022039800238cf482cb2d68002d"
            + "00f0b680bbf808006968040ac0b28142e5d0ade08cf46ccd83464ff0ff31bbf8"
            + "080051fa80f1c6b2040a032912d20299c868012825d10020012c00904ff00100"
            + "019018bf002403983146012223468cf45acc8de0b6b3042e40f08a80002c6bd0"
            + "0298d0e90c56039fb54267d035f9021b384602228cf4aacbae42f7d19bf80940"
            + "5ce0d1e90585304629465af42aca0f4658f8270000286bd0d0f800a0daf80480"
            + "464592d0daf80090b9f1000f60d0d9f80480294640465af414ca5046ca46b942"
            + "eed055e0dbf804004ff6ff71084210d1b0f5803f0dd29bf810100222dbf80000"
            + "cde90021012102b2031403988cf406cd3ee0029a01b201ee101a001492ed010a"
            + "b8eec11ab8eec00a11694843012181ee001a02ee100a022011ee102ab8eec22a"
            + "00904ff0ff300190039882ee000a10ee103a8cf4e2cb1be00024039f00ee104a"
            + "0397002c4ff00200b8ee400a");
    private static final Edit[] WHEEL_EDITS = {
        new Edit(0xbc, hex("802c029828bf0c30d0e90c56039f05e0")),
        new Edit(0xdc, hex("9bf90940")),
        new Edit(0x1a8, hex("b8eec00a")),
    };

    // Leaving the game while it starts. A window that comes before the game object exists is only
    // noted (MC_ENGINE +0x11), and the display is started for it once the object is there. The note
    // stayed when that window went away in between: Home or a locked screen at that moment made the
    // game start the display without a window, get no GL and call a GL function that was not loaded,
    // on the phones it was made for too. engine_term_display now clears the note. Without a GL
    // context, which is always so before the object exists, it did no more than log a line there:
    //   +0x20 movs r0, #0; strb r0, [r4, #0x11]
    //   +0x24 b +0x2e                     the rest of the function
    // The next window finds the object and starts the display as usual.
    private static final String WINDOW_FUNCTION = "_Z19engine_term_displayP9MC_ENGINE";
    private static final byte[] WINDOW_ORIGINAL = hex(
            "10b518490446184a052079447a44e6f7"
            + "9ae7a06920b115487844e6f778e206e0"
            + "13490520134a79447a44e6f78ce76069"
            + "98b1002100220023e7f792e0a1690029"
            + "1cbf6069e7f792e0e16900291cbf6069"
            + "e7f792e06069e7f796e00020c4e90500"
            + "e06110bd");
    private static final Edit[] WINDOW_EDITS = {
        new Edit(0x20, hex("0020607403e0")),
    };

    // Leaving while it loads. Loading keeps the game's thread busy for 5 to 6 seconds here, and the
    // game's onPause makes Android's main thread wait until that thread has seen the pause. Android
    // gives an app 5 seconds to notice that it lost the focus, so Home during the load ended in
    // "Minecraft PE isn't responding". The game's thread gets the pause through the same queue as
    // all the rest, in order, so onPause no longer waits; onStop and the end of the window, which
    // come right after it, still do. onPause has no symbol: it is 0x33c after ANativeActivity_onCreate.
    //   +0x44 b +0x58                     in place of beq: past the wait, to the unlock
    private static final String PAUSE_FUNCTION = "ANativeActivity_onCreate";
    private static final int PAUSE_START = 0x33c;
    private static final byte[] PAUSE_ORIGINAL = hex(
            "70b582b0c66906f140042046def784e4"
            + "f06c0d218df807100df107010122dff7"
            + "38e101280cd0def756e50068def758e5"
            + "0c4903460c4a062079447a44def7c0e4"
            + "b06b0d2808d006f1440528462146dff7"
            + "1ae1b06b0d28f8d1204602b0bde87040"
            + "52f0f2bc");
    private static final Edit[] PAUSE_EDITS = {
        new Edit(0x44, hex("08e0")),
    };

    private GamePatches() {}

    /** Bytes written at an offset into a function. */
    private static final class Edit {
        final int offset;
        final byte[] bytes;

        Edit(int offset, byte[] bytes) {
            this.offset = offset;
            this.bytes = bytes;
        }
    }

    /** Applies the fixes to the imported game's libraries; one that does not apply is logged. */
    static void apply(File libDir) {
        apply(libDir, "custom skin picker", SKIN_FUNCTION, SKIN_ORIGINAL, SKIN_EDITS);
        apply(libDir, "frame time", TIMER_FUNCTION, TIMER_ORIGINAL, TIMER_EDITS);
        apply(libDir, "mouse wheel", WHEEL_FUNCTION, WHEEL_ORIGINAL, WHEEL_EDITS);
        apply(libDir, "mouse pointer", POINTER_FUNCTION, POINTER_ORIGINAL, POINTER_EDITS);
        apply(libDir, "window gone during start", WINDOW_FUNCTION, WINDOW_ORIGINAL, WINDOW_EDITS);
        apply(libDir, "pause during start", PAUSE_FUNCTION, PAUSE_START, PAUSE_ORIGINAL, PAUSE_EDITS);
    }

    private static void apply(File libDir, String what, String function, byte[] original, Edit[] edits) {
        apply(libDir, what, function, 0, original, edits);
    }

    /** The same for code that starts some bytes after a symbol. */
    private static void apply(File libDir, String what, String function, int start, byte[] original, Edit[] edits) {
        File library = new File(libDir, LIBRARY);
        try {
            Log.i(TAG, what + ": " + patch(library, function, start, original, edits));
        } catch (IOException | RuntimeException e) {
            Log.w(TAG, what + ": cannot patch " + library, e);
        }
    }

    /** Applies edits to the code start bytes after a function's symbol when its bytes are expected. */
    private static String patch(File library, String function, int start, byte[] expected, Edit[] edits)
            throws IOException {
        byte[] patched = expected.clone();
        for (Edit edit : edits) System.arraycopy(edit.bytes, 0, patched, edit.offset, edit.bytes.length);
        // Imported libraries are read-only (PluginFiles.extractLibraries).
        if (!library.setWritable(true, true)) throw new IOException("cannot make " + library + " writable");
        try (RandomAccessFile file = new RandomAccessFile(library, "rw")) {
            MappedByteBuffer elf = file.getChannel().map(FileChannel.MapMode.READ_WRITE, 0, file.length());
            elf.order(ByteOrder.LITTLE_ENDIAN);
            int symbol = symbolOffset(elf, function);
            int at = symbol + start;
            if (symbol < 0 || at + expected.length > elf.limit()) return function + " not found, unchanged";
            boolean isOriginal = true;
            boolean isPatched = true;
            for (int i = 0; i < expected.length; i++) {
                byte b = elf.get(at + i);
                isOriginal &= b == expected[i];
                isPatched &= b == patched[i];
            }
            if (isPatched) return "already patched";
            if (!isOriginal) return function + " is not the known build, unchanged";
            for (int i = 0; i < patched.length; i++) elf.put(at + i, patched[i]);
            elf.force();
            return "patched";
        } finally {
            if (!library.setReadOnly()) Log.w(TAG, "cannot make " + library + " read-only again");
        }
    }

    /** File offset of a dynamic symbol's code in an ELF32 little-endian library, or -1. */
    private static int symbolOffset(MappedByteBuffer elf, String name) {
        if (elf.limit() < 52 || elf.getInt(0) != 0x464c457f || elf.get(4) != 1 || elf.get(5) != 1) return -1;
        int dynamic = -1;
        int dynamicEnd = -1;
        for (int i = 0, phnum = elf.getShort(44) & 0xffff; i < phnum; i++) {
            int ph = elf.getInt(28) + i * 32;
            if (elf.getInt(ph) == 2) {  // PT_DYNAMIC
                dynamic = elf.getInt(ph + 4);
                dynamicEnd = dynamic + elf.getInt(ph + 16);
            }
        }
        int hash = -1;
        int strtab = -1;
        int symtab = -1;
        for (int d = dynamic; d >= 0 && d + 8 <= dynamicEnd && elf.getInt(d) != 0; d += 8) {
            int tag = elf.getInt(d);
            if (tag == 4) hash = fileOffset(elf, elf.getInt(d + 4));         // DT_HASH
            else if (tag == 5) strtab = fileOffset(elf, elf.getInt(d + 4));  // DT_STRTAB
            else if (tag == 6) symtab = fileOffset(elf, elf.getInt(d + 4));  // DT_SYMTAB
        }
        if (hash < 0 || strtab < 0 || symtab < 0) return -1;
        byte[] wanted = name.getBytes(StandardCharsets.US_ASCII);
        int buckets = elf.getInt(hash);
        int chains = hash + 8 + 4 * buckets;
        for (int i = elf.getInt(hash + 8 + 4 * (int) (elfHash(wanted) % buckets)); i != 0; i = elf.getInt(chains + 4 * i)) {
            int symbol = symtab + 16 * i;
            if (nameEquals(elf, strtab + elf.getInt(symbol), wanted)) {
                return fileOffset(elf, elf.getInt(symbol + 4) & ~1);  // Thumb bit
            }
        }
        return -1;
    }

    /** The file offset of a virtual address inside a PT_LOAD segment, or -1. */
    private static int fileOffset(MappedByteBuffer elf, int address) {
        for (int i = 0, phnum = elf.getShort(44) & 0xffff; i < phnum; i++) {
            int ph = elf.getInt(28) + i * 32;
            int vaddr = elf.getInt(ph + 8);
            if (elf.getInt(ph) == 1 && address - vaddr >= 0 && address - vaddr < elf.getInt(ph + 16)) {
                return elf.getInt(ph + 4) + (address - vaddr);
            }
        }
        return -1;
    }

    private static long elfHash(byte[] name) {
        long h = 0;
        for (byte b : name) {
            h = (h << 4) + (b & 0xff);
            long g = h & 0xf0000000L;
            if (g != 0) h ^= g >>> 24;
            h &= ~g;
        }
        return h;
    }

    private static boolean nameEquals(MappedByteBuffer elf, int at, byte[] wanted) {
        if (at < 0 || at + wanted.length >= elf.limit()) return false;
        for (int i = 0; i < wanted.length; i++) {
            if (elf.get(at + i) != wanted[i]) return false;
        }
        return elf.get(at + wanted.length) == 0;
    }

    private static byte[] hex(String digits) {
        byte[] out = new byte[digits.length() / 2];
        for (int i = 0; i < out.length; i++) out[i] = (byte) Integer.parseInt(digits.substring(2 * i, 2 * i + 2), 16);
        return out;
    }
}
