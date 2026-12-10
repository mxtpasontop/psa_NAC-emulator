"""Decrypt an S/MIME firmware file with the OpenSSL 3 libcrypto that ships with QEMU.

Equivalent to `openssl smime -decrypt -in SOURCE -inkey KEY -out OUTPUT` for
machines without the openssl command line tool. Uses tools/qemu/libcrypto-3-x64.dll
(or any libcrypto 3 found by --library) through ctypes.
"""
from pathlib import Path
import argparse
import ctypes
import os

BASE = Path(__file__).resolve().parents[1]


def load_libcrypto(library=None):
    candidates = [Path(library)] if library else [BASE/'tools/qemu/libcrypto-3-x64.dll']
    for candidate in candidates:
        if candidate.is_file():
            if hasattr(os, 'add_dll_directory'):
                os.add_dll_directory(str(candidate.parent))
            crypto = ctypes.CDLL(str(candidate))
            break
    else:
        raise FileNotFoundError('libcrypto 3 not found; expected tools/qemu/libcrypto-3-x64.dll')
    pointer = ctypes.c_void_p
    for name, restype, argtypes in [
        ('BIO_new_file', pointer, [ctypes.c_char_p, ctypes.c_char_p]),
        ('BIO_free', ctypes.c_int, [pointer]),
        ('PEM_read_bio_PrivateKey', pointer, [pointer, pointer, pointer, pointer]),
        ('EVP_PKEY_free', None, [pointer]),
        ('SMIME_read_CMS', pointer, [pointer, ctypes.POINTER(pointer)]),
        ('CMS_ContentInfo_free', None, [pointer]),
        ('CMS_decrypt', ctypes.c_int, [pointer, pointer, pointer, pointer, pointer, ctypes.c_uint]),
        ('ERR_get_error', ctypes.c_ulong, []),
        ('ERR_error_string_n', None, [ctypes.c_ulong, ctypes.c_char_p, ctypes.c_size_t]),
    ]:
        function = getattr(crypto, name)
        function.restype = restype
        function.argtypes = argtypes
    return crypto


def last_error(crypto):
    code = crypto.ERR_get_error()
    if not code:
        return 'unknown OpenSSL error'
    text = ctypes.create_string_buffer(256)
    crypto.ERR_error_string_n(code, text, len(text))
    return text.value.decode(errors='replace')


def decrypt_file(source, key, output, library=None):
    crypto = load_libcrypto(library)
    source, key, output = Path(source), Path(key), Path(output)
    temporary = output.with_name(output.name+'.partial')
    key_bio = crypto.BIO_new_file(str(key).encode(), b'r')
    if not key_bio:
        raise OSError(f'Cannot open key: {last_error(crypto)}')
    pkey = crypto.PEM_read_bio_PrivateKey(key_bio, None, None, None)
    crypto.BIO_free(key_bio)
    if not pkey:
        raise ValueError(f'Cannot read private key: {last_error(crypto)}')
    in_bio = out_bio = cms = None
    try:
        in_bio = crypto.BIO_new_file(str(source).encode(), b'rb')
        if not in_bio:
            raise OSError(f'Cannot open input: {last_error(crypto)}')
        cms = crypto.SMIME_read_CMS(in_bio, None)
        if not cms:
            raise ValueError(f'Not an S/MIME message: {last_error(crypto)}')
        out_bio = crypto.BIO_new_file(str(temporary).encode(), b'wb')
        if not out_bio:
            raise OSError(f'Cannot open output: {last_error(crypto)}')
        if crypto.CMS_decrypt(cms, pkey, None, None, out_bio, 0) != 1:
            raise ValueError(f'Decryption failed: {last_error(crypto)}')
        crypto.BIO_free(out_bio)
        out_bio = None
        temporary.replace(output)
    finally:
        if out_bio:
            crypto.BIO_free(out_bio)
        if in_bio:
            crypto.BIO_free(in_bio)
        if cms:
            crypto.CMS_ContentInfo_free(cms)
        crypto.EVP_PKEY_free(pkey)
        temporary.unlink(missing_ok=True)
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path)
    parser.add_argument('key', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--library', type=Path)
    args = parser.parse_args()
    decrypt_file(args.source, args.key, args.output, args.library)
    print(f'Decrypted {args.output}: {args.output.stat().st_size:,} bytes')


if __name__ == '__main__':
    main()
