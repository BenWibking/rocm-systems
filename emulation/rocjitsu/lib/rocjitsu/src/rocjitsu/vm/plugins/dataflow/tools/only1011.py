# Record each RYS_per_atom_jk_ip1 call's contribution to ejk, keyed by shell quartet.
import sys, json, ctypes, numpy as np, cupy as cp, pyscf
from gpu4pyscf.lib.cupy_helper import load_library
from gpu4pyscf.scf import jk
import gpu4pyscf.grad.rhf as grhf
lib = grhf.libvhf_rys
orig = lib.RYS_per_atom_jk_ip1
rec = []; MOL = OPT = LOC = None
def wrapped(*a):
    global MOL, OPT, LOC
    ejk_ptr = a[0].value; shls = list(a[11]); scheme = list(a[10]); natm = a[-5].value
    before = np.empty(natm*3); cp.cuda.runtime.deviceSynchronize()
    cp.cuda.runtime.memcpy(before.ctypes.data, ejk_ptr, before.nbytes, 2)
    g0 = [int(np.searchsorted(LOC, list(a[11])[2*n], side="right")-1) for n in range(4)]
    if [int(OPT.sorted_mol.uniq_l_ctr[x,0]) for x in g0] != [1,0,1,1]: return 0
    tmp = cp.zeros(natm*3); a = list(a); real = a[0]; a[0] = ctypes.c_void_p(tmp.data.ptr)
    err = orig(*a); cp.cuda.runtime.deviceSynchronize()
    d = tmp.get(); a[0] = real
    real_arr = cp.ndarray((natm*3,), dtype=cp.float64, memptr=cp.cuda.MemoryPointer(cp.cuda.UnownedMemory(ejk_ptr, natm*24, None), 0)); real_arr += tmp
    after = np.empty(natm*3); cp.cuda.runtime.memcpy(after.ctypes.data, ejk_ptr, after.nbytes, 2)
    g = [int(np.searchsorted(LOC, shls[2*n], side='right')-1) for n in range(4)]
    ls = [int(OPT.sorted_mol.uniq_l_ctr[x,0]) for x in g]; nps = [int(OPT.sorted_mol.uniq_l_ctr[x,1]) for x in g]
    rec.append(dict(l=ls, nprim=nps, scheme=scheme, shls=shls, delta=d.tolist(), err=err))
    return err
lib.RYS_per_atom_jk_ip1 = wrapped
basis = sys.argv[1]
mol = MOL = pyscf.M(atom='O 0 0.7375 -0.0528; O 0 -0.7375 -0.1528', basis=basis)
np.random.seed(12); nao = mol.nao
dm = np.random.rand(nao, nao) - .5; dm1 = dm - dm.T
opt = OPT = jk._VHFOpt(mol).build(); LOC = np.append(0, np.cumsum(opt.sorted_mol.l_ctr_counts))
ejk = grhf._jk_energy_per_atom(opt, dm1, j_factor=0, k_factor=1.)
ref = np.einsum('xijkl,jk,li->x', mol.intor('int2e_ip1')[:,:nao//2], dm1, dm1[:,:nao//2])
print(json.dumps(dict(basis=basis, err=float(abs(ejk[0]-ref).max()), calls=rec)))
