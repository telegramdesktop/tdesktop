'''
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
'''
# Derives a fork's update signing keys from the FORK_UPDATE_SECRET variable.
# Writes the public trust files over the ones from Telegram in --keys-loc
# and the private release key to --private-key. The same secret always gives
# the same keys, installed apps accept only updates signed with them.
import argparse, base64, hashlib, json, os, subprocess, sys

KEY_ID = 'fork-release'
MIN_SECRET = 40

def private_pem(secret, purpose):
    seed = hashlib.scrypt(secret, salt=b'tdesktop-fork-' + purpose,
        n=2 ** 15, r=8, p=1, maxmem=2 ** 26, dklen=32)
    der = bytes.fromhex('302e020100300506032b657004220420') + seed
    return (b'-----BEGIN PRIVATE KEY-----\n' + base64.b64encode(der)
        + b'\n-----END PRIVATE KEY-----\n')

def write(path, data):
    with open(path, 'wb') as f:
        f.write(data)

def openssl(*arguments):
    return subprocess.run(('openssl',) + arguments,
        check=True, stdout=subprocess.PIPE).stdout

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--keys-loc', required=True)
    parser.add_argument('--private-key', required=True)
    args = parser.parse_args()

    secret = os.environ.get('FORK_UPDATE_SECRET', '').strip().encode()
    if len(secret) < MIN_SECRET:
        sys.exit('FORK_UPDATE_SECRET must be a random string of at least '
            + str(MIN_SECRET) + ' characters.')

    write(args.private_key, private_pem(secret, b'release'))
    public = openssl('pkey', '-in', args.private_key,
        '-pubout', '-outform', 'DER')[-32:]
    manifest = os.path.join(args.keys_loc, 'manifest.min.json')
    write(manifest, json.dumps({
        'format': 1,
        'manifest_version': 1,
        'keys': [{
            'id': KEY_ID,
            'alg': 'Ed25519',
            'x': base64.urlsafe_b64encode(public).decode().rstrip('='),
        }],
        'channels': {'stable': [[KEY_ID]]},
        'revoked': [],
    }, separators=(',', ':')).encode())

    root = args.private_key + '.root'
    write(root, private_pem(secret, b'root'))
    try:
        write(os.path.join(args.keys_loc, 'root-public.pem'),
            openssl('pkey', '-in', root, '-pubout'))
        write(os.path.join(args.keys_loc, 'manifest.sig'),
            openssl('pkeyutl', '-sign', '-rawin', '-inkey', root,
                '-in', manifest))
    finally:
        os.remove(root)

if __name__ == '__main__':
    main()
