// yaz0c: Yaz0 decompression in C for the on-device packer (shader_split.py yaz0 uses it when it imports; its pure-Python loop is the fallback).
// Super Mario 3D World / Captain Toad keep most of their RomFS as .szs (SARC in Yaz0): the Python loop made "Finding the shaders" take a quarter of an hour on the phone.
// Same format as shader_split.py yaz0: "Yaz0", u32 BE size, 8 reserved, then groups of a header byte (1 = literal, 0 = back-reference).
#define PY_SSIZE_T_CLEAN
#include <Python.h>
#include <string.h>

static PyObject *decompress(PyObject *self, PyObject *arg) {
    (void)self;
    Py_buffer in;
    if (PyObject_GetBuffer(arg, &in, PyBUF_SIMPLE) < 0) return NULL;
    const unsigned char *s = in.buf; Py_ssize_t sn = in.len;
    if (sn < 16) { PyBuffer_Release(&in); PyErr_SetString(PyExc_ValueError, "Yaz0: shorter than its header"); return NULL; }
    size_t n = (size_t)s[4] << 24 | (size_t)s[5] << 16 | (size_t)s[6] << 8 | s[7];
    PyObject *res = PyBytes_FromStringAndSize(NULL, (Py_ssize_t)n);
    if (!res) { PyBuffer_Release(&in); return NULL; }
    unsigned char *out = (unsigned char *)PyBytes_AS_STRING(res);
    size_t o = 0; Py_ssize_t si = 16; const char *err = NULL;
    Py_BEGIN_ALLOW_THREADS
    while (o < n) {
        if (si >= sn) { err = "Yaz0: the stream ends before its size"; break; }
        unsigned h = s[si++];
        for (int b = 0; b < 8 && o < n; b++, h <<= 1) {
            if (h & 0x80) {
                if (si >= sn) { err = "Yaz0: the stream ends before its size"; break; }
                out[o++] = s[si++];
            } else {
                if (si + 1 >= sn) { err = "Yaz0: the stream ends before its size"; break; }
                unsigned b1 = s[si], b2 = s[si + 1]; si += 2;
                size_t dist = ((size_t)(b1 & 15) << 8 | b2) + 1, ln = b1 >> 4;
                if (ln) ln += 2;
                else { if (si >= sn) { err = "Yaz0: the stream ends before its size"; break; } ln = (size_t)s[si++] + 0x12; }
                if (dist > o) { err = "Yaz0: a back-reference reaches before the start"; break; }
                if (ln > n - o) ln = n - o;
                for (size_t k = 0; k < ln; k++, o++) out[o] = out[o - dist];   // byte by byte: overlapping copies repeat the run
            }
        }
        if (err) break;
    }
    Py_END_ALLOW_THREADS
    PyBuffer_Release(&in);
    if (err) { Py_DECREF(res); PyErr_SetString(PyExc_ValueError, err); return NULL; }
    return res;
}

static PyMethodDef methods[] = {{"decompress", decompress, METH_O, "Yaz0 bytes -> the decompressed bytes"}, {NULL, NULL, 0, NULL}};
static struct PyModuleDef mod = {PyModuleDef_HEAD_INIT, "yaz0c", NULL, -1, methods, NULL, NULL, NULL, NULL};
PyMODINIT_FUNC PyInit_yaz0c(void) { return PyModule_Create(&mod); }
