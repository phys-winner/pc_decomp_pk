"""Integer-helper classification must not accidentally admit an x87 observer."""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from x87_scalar import rewrite


def body(statement):
    return ("void sub_00401000(void) {\nRECOMP_REGS_LOCALS;\n" + statement +
            "\nRECOMP_CALL(sub_00402000); RECOMP_REGS_OUT();\n}\n").encode()


def test_integer_helpers_skip_x87_copies():
    for helper in ("divide", "imul", "signed", "read", "write", "mmx_pmaxsw"):
        result = rewrite(body("lift32_" + helper + "();"))
        assert b"RECOMP_REGS_LOCALS_INT;" in result
        assert b"RECOMP_CALL_INT(" in result
        assert b"RECOMP_REGS_OUT_INT();" in result


def test_observers_and_unknown_helpers_keep_x87_copies():
    for statement in ("lift32_fist_status();", "lift32_env();", "lift32_fninit();",
                      "lift32_status();", "lift32_fscale();", "lift32_shadow_sign();",
                      "lift32_divide_extra();", "lift32_new_helper();", "fp_pop();",
                      "fp_occupy(3);", "RECOMP_EH_ENTER();", "RECOMP_MSVC_SETJMP();"):
        assert b"RECOMP_REGS_LOCALS_INT" not in rewrite(body(statement))


def test_integer_helpers_do_not_mask_x87_work():
    for statement in ("fp_push(1);", "_st[0] = 2;", "g_st_i64[1] = 3;",
                      "void_fpu_save32(0);", "CPUID(0,0,0,0);"):
        assert b"RECOMP_REGS_LOCALS_INT" not in rewrite(body("lift32_imul(); " + statement))


def test_status_is_private_in_x87_frames():
    result = rewrite(body("fp_push(1); g_fpu_sw=0x200; void_fpu_cmp=0x14700; _fpu_cmp=1;"))
    assert b"l_sw=0x200" in result and b"l_fcmp=0x14700; l_fcmp=1" in result
    assert b"g_fpu_sw" not in result and b"void_fpu_cmp" not in result


def test_payload_references_track_slots_including_addresses():
    result = rewrite(body("_st[0] += _st[7]; lift32_shadow_sign(&g_st_i64[3], 1);"))
    assert b"RECOMP_ST(0) += RECOMP_ST(7)" in result
    assert b"&RECOMP_SI(3)" in result


def test_pop_in_payload_assignment_requires_sequencing():
    for statement in ("_st[0] += fp_pop();", "g_st_i64[2] = (int64_t)fp_pop();"):
        try:
            rewrite(body(statement))
        except ValueError as error:
            assert "sequenced lowering" in str(error)
        else:
            raise AssertionError("unsequenced payload assignment accepted")
