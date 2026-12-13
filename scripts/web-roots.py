"""Convert the selected public CA keys into BearSSL trust anchors (offline)."""
import sys
from pathlib import Path
from cryptography import x509
from cryptography.hazmat.primitives.asymmetric import rsa, ec
from cryptography.hazmat.primitives.serialization import Encoding, PublicFormat

def array(data):
    return '(unsigned char[]){' + ','.join(map(str, data)) + '}'

def integer(n):
    return n.to_bytes((n.bit_length()+7)//8, 'big')

for path in sys.argv[1:]:
    cert = x509.load_pem_x509_certificate(Path(path).read_bytes())
    dn = cert.subject.public_bytes()
    key = cert.public_key()
    if isinstance(key, rsa.RSAPublicKey):
        nums = key.public_numbers()
        n, e = integer(nums.n), integer(nums.e)
        desc = f'BR_KEYTYPE_RSA, {{.rsa={{{array(n)},{len(n)},{array(e)},{len(e)}}}}}'
    else:
        assert isinstance(key, ec.EllipticCurvePublicKey)
        curve = {'secp256r1':23, 'secp384r1':24, 'secp521r1':25}[key.curve.name]
        q = key.public_bytes(Encoding.X962, PublicFormat.UncompressedPoint)
        desc = f'BR_KEYTYPE_EC, {{.ec={{{curve},{array(q)},{len(q)}}}}}'
    print('/*', Path(path).name, '*/')
    print(f'{{{{{array(dn)},{len(dn)}}},BR_X509_TA_CA,{{{desc}}}}},')
