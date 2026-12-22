"""the certificates of certchain_test.c and https_test.c: a root, two issuers below it and every way a server's chain can be wrong
usage: certchain_certs.py <out.h>"""
import datetime
import sys

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec, rsa
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID, ObjectIdentifier

HOST = 'files.blox7.test'
NOW = datetime.datetime(2026, 12, 22, 12)
YEAR = datetime.timedelta(days=365)
serial = 0x1000


def name(text):
    return x509.Name([x509.NameAttribute(NameOID.ORGANIZATION_NAME, 'Blox7 test'), x509.NameAttribute(NameOID.COMMON_NAME, text)])


def make(subject, key, issuer, issuer_key, ca=None, hosts=None, start=NOW - YEAR, end=NOW + YEAR, usages=None, extra=(), path=None,
         sign_usage=True, algorithm=None):
    global serial
    serial += 1
    b = (x509.CertificateBuilder().subject_name(name(subject)).issuer_name(name(issuer)).public_key(key.public_key())
         .serial_number(serial).not_valid_before(start).not_valid_after(end))
    if ca is not None:
        b = b.add_extension(x509.BasicConstraints(ca, path), True)
    if ca:
        b = b.add_extension(x509.KeyUsage(not sign_usage, False, False, False, False, sign_usage, sign_usage, False, False), True)
    if hosts:
        b = b.add_extension(x509.SubjectAlternativeName([x509.DNSName(h) for h in hosts]), False)
    if usages:
        b = b.add_extension(x509.ExtendedKeyUsage(usages), False)
    for extension, critical in extra:
        b = b.add_extension(extension, critical)
    return b.sign(issuer_key, algorithm or hashes.SHA256())


def der(cert):
    return cert.public_bytes(serialization.Encoding.DER)


def broken(data, at):
    data = bytearray(data)
    data[at] ^= 0x01
    return bytes(data)


def rsa_key(bits=2048):
    return rsa.generate_private_key(65537, bits)


server, client = ExtendedKeyUsageOID.SERVER_AUTH, ExtendedKeyUsageOID.CLIENT_AUTH
root_key, issuer_key, leaf_key, other_key = (rsa_key() for _ in range(4))
weak_key = rsa_key(1024)
ec_issuer_key, ec_leaf_key = ec.generate_private_key(ec.SECP384R1()), ec.generate_private_key(ec.SECP256R1())
root = make('Root', root_key, 'Root', root_key, True)
issuer = make('Issuer', issuer_key, 'Root', root_key, True, path=0)
ec_issuer = make('EC issuer', ec_issuer_key, 'Root', root_key, True)


def leaf(**k):
    given = dict(ca=False, hosts=[HOST], usages=[server])
    given.update(k)
    signer = given.pop('signer', ('Issuer', issuer_key))
    return make(given.pop('subject', HOST), given.pop('key', leaf_key), *signer, **given)


good = leaf()
cases = [
    ('rsa', 1, [good, issuer]),
    ('ec', 1, [leaf(key=ec_leaf_key, signer=('EC issuer', ec_issuer_key), algorithm=hashes.SHA384()), ec_issuer]),
    ('root sent too', 1, [good, issuer, root]),
    ('sent in another order', 1, [good, root, issuer]),
    ('a stranger in between', 1, [good, ec_issuer, issuer]),
    ('wildcard name', 1, [leaf(hosts=['*.blox7.test']), issuer]),
    ('second name', 1, [leaf(hosts=['www.blox7.test', HOST]), issuer]),
    ('no purpose named', 1, [leaf(usages=None), issuer]),
    ('server and client', 1, [leaf(usages=[server, client]), issuer]),
    ('wrong name', 0, [leaf(hosts=['www.blox7.test']), issuer]),
    ('name only as common name', 0, [leaf(hosts=None), issuer]),
    ('wildcard too wide', 0, [leaf(hosts=['*.test']), issuer]),
    ('wildcard for two parts', 0, [leaf(hosts=['*.test', '*.other.blox7.test']), issuer]),
    ('expired', 0, [leaf(start=NOW - 2 * YEAR, end=NOW - datetime.timedelta(days=1)), issuer]),
    ('not valid yet', 0, [leaf(start=NOW + datetime.timedelta(days=1)), issuer]),
    ('expired issuer', 0, [good, make('Issuer', issuer_key, 'Root', root_key, True, start=NOW - 2 * YEAR, end=NOW - datetime.timedelta(days=1))]),
    ('self-signed', 0, [make(HOST, leaf_key, HOST, leaf_key, False, [HOST], usages=[server])]),
    ('self-signed as an authority', 0, [make(HOST, leaf_key, HOST, leaf_key, True, [HOST], usages=[server])]),
    ('a root of the same name with another key', 0, [good, make('Issuer', issuer_key, 'Root', other_key, True), make('Root', other_key, 'Root', other_key, True)]),
    ('signed by another key', 0, [leaf(signer=('Issuer', other_key)), issuer]),
    ('broken signature', 0, [broken(der(good), -20), issuer]),
    ('broken content', 0, [broken(der(good), 200), issuer]),
    ('broken issuer signature', 0, [good, broken(der(issuer), -20)]),
    ('no issuer', 0, [good]),
    ('issuer is no authority', 0, [good, make('Issuer', issuer_key, 'Root', root_key, False)]),
    ('issuer says nothing', 0, [good, make('Issuer', issuer_key, 'Root', root_key)]),
    ('issuer must not sign', 0, [good, make('Issuer', issuer_key, 'Root', root_key, True, sign_usage=False)]),
    ('one issuer too many', 0, [leaf(signer=('Below', other_key)), make('Below', other_key, 'Issuer', issuer_key, True), issuer]),
    ('only for clients', 0, [leaf(usages=[client]), issuer]),
    ('issuer only for clients', 0, [good, make('Issuer', issuer_key, 'Root', root_key, True, usages=[client])]),
    ('for signing answers', 0, [leaf(usages=[server, ExtendedKeyUsageOID.OCSP_SIGNING]), issuer]),
    ('server is an authority', 0, [leaf(ca=True), issuer]),
    ('issuer with name limits', 0, [good, make('Issuer', issuer_key, 'Root', root_key, True, extra=[(x509.NameConstraints([x509.DNSName('blox7.test')], None), False)])]),
    ('unknown critical extension', 0, [leaf(extra=[(x509.UnrecognizedExtension(ObjectIdentifier('1.3.6.1.4.1.55555.1'), b'\x05\x00'), True)]), issuer]),
    ('weak issuer key', 0, [leaf(signer=('Issuer', weak_key)), make('Issuer', weak_key, 'Root', root_key, True)]),
    ('revoked', 2, [leaf(), issuer]),
]
with open(sys.argv[1], 'w', encoding='ascii', newline='\n') as f:
    f.write('/* made by certchain_certs.py */\n')

    def array(label, data, kind='static const'):
        f.write(f'{kind} unsigned char {label}[] = {{{",".join(map(str, data))}}};\n')

    numbers = root_key.public_key().public_numbers()
    array('kRootName', root.subject.public_bytes(), 'static')
    array('kRootN', numbers.n.to_bytes(256, 'big'), 'static')
    array('kRootE', numbers.e.to_bytes(3, 'big'), 'static')
    private = leaf_key.private_numbers()
    f.write(f'enum {{ kKeyBits = {leaf_key.key_size} }};\n')
    for label, number in (('kKeyP', private.p), ('kKeyQ', private.q), ('kKeyDp', private.dmp1), ('kKeyDq', private.dmq1), ('kKeyIq', private.iqmp)):
        array(label, number.to_bytes((number.bit_length() + 7) // 8, 'big'), 'static')
    rows = []
    for i, (label, wanted, chain) in enumerate(cases):
        sent = []
        for j, cert in enumerate(chain):
            data = cert if isinstance(cert, bytes) else der(cert)
            array(f'kCert{i}_{j}', data)
            sent.append(f'{{kCert{i}_{j}, sizeof kCert{i}_{j}}}')
        rows.append(f'    {{"{label}", {wanted}, {len(chain)}, {{{", ".join(sent)}}}}},\n')
    f.write('static const struct {\n    const char *name;\n    int wanted, count;\n    struct { const unsigned char *data; size_t size; } sent[4];\n} kCases[] = {\n')
    f.write(''.join(rows) + '};\n')
print(len(cases), 'chains')
