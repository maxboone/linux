// SPDX-License-Identifier: GPL-2.0
/*
 * PCI Endpoint *Function* (EPF) library
 *
 * Copyright (C) 2017 Texas Instruments
 * Author: Kishon Vijay Abraham I <kishon@ti.com>
 */

#include <linux/device.h>
#include <linux/dma-mapping.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/slab.h>
#include <linux/module.h>

#include <linux/pci-epc.h>
#include <linux/pci-epf.h>
#include <linux/pci-ep-cfs.h>

static DEFINE_MUTEX(pci_epf_mutex);

static const struct bus_type pci_epf_bus_type;
static const struct device_type pci_epf_type;

/**
 * pci_epf_unbind() - Notify the function driver that the binding between the
 *		      EPF device and EPC device has been lost
 * @epf: the EPF device which has lost the binding with the EPC device
 *
 * Invoke to notify the function driver that the binding between the EPF device
 * and EPC device has been lost.
 */
void pci_epf_unbind(struct pci_epf *epf)
{
	struct pci_epf *epf_vf;

	if (!epf->driver) {
		dev_WARN(&epf->dev, "epf device not bound to driver\n");
		return;
	}

	mutex_lock(&epf->lock);
	list_for_each_entry(epf_vf, &epf->pci_vepf, list) {
		if (epf_vf->is_bound)
			epf_vf->driver->ops->unbind(epf_vf);
	}
	if (epf->is_bound)
		epf->driver->ops->unbind(epf);
	mutex_unlock(&epf->lock);
	module_put(epf->driver->owner);
}
EXPORT_SYMBOL_GPL(pci_epf_unbind);

/**
 * pci_epf_bind() - Notify the function driver that the EPF device has been
 *		    bound to a EPC device
 * @epf: the EPF device which has been bound to the EPC device
 *
 * Invoke to notify the function driver that it has been bound to a EPC device
 */
int pci_epf_bind(struct pci_epf *epf)
{
	struct device *dev = &epf->dev;
	struct pci_epf *epf_vf;
	u8 func_no, vfunc_no;
	struct pci_epc *epc;
	int ret;

	if (!epf->driver) {
		dev_WARN(dev, "epf device not bound to driver\n");
		return -EINVAL;
	}

	if (!try_module_get(epf->driver->owner))
		return -EAGAIN;

	mutex_lock(&epf->lock);
	list_for_each_entry(epf_vf, &epf->pci_vepf, list) {
		vfunc_no = epf_vf->vfunc_no;

		if (vfunc_no < 1) {
			dev_err(dev, "Invalid virtual function number\n");
			ret = -EINVAL;
			goto ret;
		}

		epc = epf->epc;
		func_no = epf->func_no;
		if (!IS_ERR_OR_NULL(epc)) {
			if (!epc->max_vfs) {
				dev_err(dev, "No support for virt function\n");
				ret = -EINVAL;
				goto ret;
			}

			if (vfunc_no > epc->max_vfs[func_no]) {
				dev_err(dev, "PF%d: Exceeds max vfunc number\n",
					func_no);
				ret = -EINVAL;
				goto ret;
			}
		}

		epc = epf->sec_epc;
		func_no = epf->sec_epc_func_no;
		if (!IS_ERR_OR_NULL(epc)) {
			if (!epc->max_vfs) {
				dev_err(dev, "No support for virt function\n");
				ret = -EINVAL;
				goto ret;
			}

			if (vfunc_no > epc->max_vfs[func_no]) {
				dev_err(dev, "PF%d: Exceeds max vfunc number\n",
					func_no);
				ret = -EINVAL;
				goto ret;
			}
		}

		epf_vf->func_no = epf->func_no;
		epf_vf->sec_epc_func_no = epf->sec_epc_func_no;
		epf_vf->epc = epf->epc;
		epf_vf->sec_epc = epf->sec_epc;
		ret = epf_vf->driver->ops->bind(epf_vf);
		if (ret)
			goto ret;
		epf_vf->is_bound = true;
	}

	ret = epf->driver->ops->bind(epf);
	if (ret)
		goto ret;
	epf->is_bound = true;

	mutex_unlock(&epf->lock);
	return 0;

ret:
	mutex_unlock(&epf->lock);
	pci_epf_unbind(epf);

	return ret;
}
EXPORT_SYMBOL_GPL(pci_epf_bind);

/**
 * pci_epf_add_vepf() - associate virtual EP function to physical EP function
 * @epf_pf: the physical EP function to which the virtual EP function should be
 *   associated
 * @epf_vf: the virtual EP function to be added
 *
 * A physical endpoint function can be associated with multiple virtual
 * endpoint functions. Invoke pci_epf_add_epf() to add a virtual PCI endpoint
 * function to a physical PCI endpoint function.
 */
int pci_epf_add_vepf(struct pci_epf *epf_pf, struct pci_epf *epf_vf)
{
	u32 vfunc_no;

	if (IS_ERR_OR_NULL(epf_pf) || IS_ERR_OR_NULL(epf_vf))
		return -EINVAL;

	if (epf_pf->epc || epf_vf->epc || epf_vf->epf_pf)
		return -EBUSY;

	if (epf_pf->sec_epc || epf_vf->sec_epc)
		return -EBUSY;

	mutex_lock(&epf_pf->lock);
	vfunc_no = find_first_zero_bit(&epf_pf->vfunction_num_map,
				       BITS_PER_LONG);
	if (vfunc_no >= BITS_PER_LONG) {
		mutex_unlock(&epf_pf->lock);
		return -EINVAL;
	}

	set_bit(vfunc_no, &epf_pf->vfunction_num_map);
	epf_vf->vfunc_no = vfunc_no;

	epf_vf->epf_pf = epf_pf;
	epf_vf->is_vf = true;

	list_add_tail(&epf_vf->list, &epf_pf->pci_vepf);
	mutex_unlock(&epf_pf->lock);

	return 0;
}
EXPORT_SYMBOL_GPL(pci_epf_add_vepf);

/**
 * pci_epf_remove_vepf() - remove virtual EP function from physical EP function
 * @epf_pf: the physical EP function from which the virtual EP function should
 *   be removed
 * @epf_vf: the virtual EP function to be removed
 *
 * Invoke to remove a virtual endpoint function from the physical endpoint
 * function.
 */
void pci_epf_remove_vepf(struct pci_epf *epf_pf, struct pci_epf *epf_vf)
{
	if (IS_ERR_OR_NULL(epf_pf) || IS_ERR_OR_NULL(epf_vf))
		return;

	mutex_lock(&epf_pf->lock);
	clear_bit(epf_vf->vfunc_no, &epf_pf->vfunction_num_map);
	epf_vf->epf_pf = NULL;
	list_del(&epf_vf->list);
	mutex_unlock(&epf_pf->lock);
}
EXPORT_SYMBOL_GPL(pci_epf_remove_vepf);

static int pci_epf_get_required_bar_size(struct pci_epf *epf, size_t *bar_size,
				size_t *aligned_mem_size,
				enum pci_barno bar,
				const struct pci_epc_features *epc_features,
				enum pci_epc_interface_type type)
{
	u64 bar_fixed_size = epc_features->bar[bar].fixed_size;
	size_t align = epc_features->align;
	size_t size = *bar_size;

	if (size < 128)
		size = 128;

	/* According to PCIe base spec, min size for a resizable BAR is 1 MB. */
	if (epc_features->bar[bar].type == BAR_RESIZABLE && size < SZ_1M)
		size = SZ_1M;

	if (epc_features->bar[bar].type == BAR_FIXED && bar_fixed_size) {
		if (size > bar_fixed_size) {
			dev_err(&epf->dev,
				"requested BAR size is larger than fixed size\n");
			return -ENOMEM;
		}
		size = bar_fixed_size;
	} else {
		/* BAR size must be power of two */
		size = roundup_pow_of_two(size);
	}

	*bar_size = size;

	/*
	 * The EPC's BAR start address must meet alignment requirements. In most
	 * cases, the alignment will match the BAR size. However, differences
	 * can occur—for example, when the fixed BAR size (e.g., 128 bytes) is
	 * smaller than the required alignment (e.g., 4 KB).
	 */
	*aligned_mem_size = align ? ALIGN(size, align) : size;

	return 0;
}

/**
 * pci_epf_free_space() - free the allocated PCI EPF register space
 * @epf: the EPF device from whom to free the memory
 * @addr: the virtual address of the PCI EPF register space
 * @bar: the BAR number corresponding to the register space
 * @type: Identifies if the allocated space is for primary EPC or secondary EPC
 *
 * Invoke to free the allocated PCI EPF register space.
 */
void pci_epf_free_space(struct pci_epf *epf, void *addr, enum pci_barno bar,
			enum pci_epc_interface_type type)
{
	struct device *dev;
	struct pci_epf_bar *epf_bar;
	struct pci_epc *epc;

	if (!addr)
		return;

	if (type == PRIMARY_INTERFACE) {
		epc = epf->epc;
		epf_bar = epf->bar;
	} else {
		epc = epf->sec_epc;
		epf_bar = epf->sec_epc_bar;
	}

	dev = epc->dev.parent;
	dma_free_coherent(dev, epf_bar[bar].mem_size, addr,
			  epf_bar[bar].phys_addr);

	epf_bar[bar].phys_addr = 0;
	epf_bar[bar].addr = NULL;
	epf_bar[bar].size = 0;
	epf_bar[bar].mem_size = 0;
	epf_bar[bar].barno = 0;
	epf_bar[bar].flags = 0;
}
EXPORT_SYMBOL_GPL(pci_epf_free_space);

/**
 * pci_epf_alloc_space() - allocate memory for the PCI EPF register space
 * @epf: the EPF device to whom allocate the memory
 * @size: the size of the memory that has to be allocated
 * @bar: the BAR number corresponding to the allocated register space
 * @epc_features: the features provided by the EPC specific to this EPF
 * @type: Identifies if the allocation is for primary EPC or secondary EPC
 *
 * Invoke to allocate memory for the PCI EPF register space.
 * Flag PCI_BASE_ADDRESS_MEM_TYPE_64 will automatically get set if the BAR
 * can only be a 64-bit BAR, or if the requested size is larger than 2 GB.
 */
void *pci_epf_alloc_space(struct pci_epf *epf, size_t size, enum pci_barno bar,
			  const struct pci_epc_features *epc_features,
			  enum pci_epc_interface_type type)
{
	struct pci_epf_bar *epf_bar;
	dma_addr_t phys_addr;
	struct pci_epc *epc;
	struct device *dev;
	size_t mem_size;
	void *space;

	if (pci_epf_get_required_bar_size(epf, &size, &mem_size, bar,
					  epc_features, type))
		return NULL;

	if (type == PRIMARY_INTERFACE) {
		epc = epf->epc;
		epf_bar = epf->bar;
	} else {
		epc = epf->sec_epc;
		epf_bar = epf->sec_epc_bar;
	}

	dev = epc->dev.parent;
	space = dma_alloc_coherent(dev, mem_size, &phys_addr, GFP_KERNEL);
	if (!space) {
		dev_err(dev, "failed to allocate mem space\n");
		return NULL;
	}

	epf_bar[bar].phys_addr = phys_addr;
	epf_bar[bar].addr = space;
	epf_bar[bar].size = size;
	epf_bar[bar].mem_size = mem_size;
	epf_bar[bar].barno = bar;
	if (upper_32_bits(size) || epc_features->bar[bar].only_64bit)
		epf_bar[bar].flags |= PCI_BASE_ADDRESS_MEM_TYPE_64;
	else
		epf_bar[bar].flags |= PCI_BASE_ADDRESS_MEM_TYPE_32;

	return space;
}
EXPORT_SYMBOL_GPL(pci_epf_alloc_space);

/**
 * pci_epf_assign_bar_space() - Assign PCI EPF BAR space
 * @epf: EPF device to assign the BAR memory
 * @size: Size of the memory that has to be assigned
 * @bar: BAR number for which the memory is assigned
 * @epc_features: Features provided by the EPC specific to this EPF
 * @type: Identifies if the assignment is for primary EPC or secondary EPC
 * @bar_addr: Address to be assigned for the @bar
 *
 * Invoke to assign memory for the PCI EPF BAR.
 * Flag PCI_BASE_ADDRESS_MEM_TYPE_64 will automatically get set if the BAR
 * can only be a 64-bit BAR, or if the requested size is larger than 2 GB.
 */
int pci_epf_assign_bar_space(struct pci_epf *epf, size_t size,
			     enum pci_barno bar,
			     const struct pci_epc_features *epc_features,
			     enum pci_epc_interface_type type,
			     dma_addr_t bar_addr)
{
	size_t bar_size, aligned_mem_size;
	struct pci_epf_bar *epf_bar;
	dma_addr_t limit;
	int pos;

	if (!size)
		return -EINVAL;

	limit = bar_addr + size - 1;

	/*
	 *  Bits:		15 14 13 12 11 10 9 8 7 6 5 4 3 2 1 0
	 *  bar_addr:		U  U  U  U  U  U  0 X X X X X X X X X
	 *  limit:		U  U  U  U  U  U  1 X X X X X X X X X
	 *
	 *  bar_addr^limit	0  0  0  0  0  0  1 X X X X X X X X X
	 *
	 *  U: unchanged address bits in range [bar_addr, limit]
	 *  X: bit 0 or 1
	 *
	 *  (bar_addr^limit) & BIT_ULL(pos) will find the first set bit from MSB
	 *  (pos). And value of (2 ^ pos) should be able to cover the BAR range.
	 */
	for (pos = 8 * sizeof(dma_addr_t) - 1; pos > 0; pos--)
		if ((limit ^ bar_addr) & BIT_ULL(pos))
			break;

	if (pos == 8 * sizeof(dma_addr_t) - 1)
		return -EINVAL;

	bar_size = BIT_ULL(pos + 1);
	if (pci_epf_get_required_bar_size(epf, &bar_size, &aligned_mem_size,
					  bar, epc_features, type))
		return -ENOMEM;

	if (type == PRIMARY_INTERFACE)
		epf_bar = epf->bar;
	else
		epf_bar = epf->sec_epc_bar;

	epf_bar[bar].phys_addr = ALIGN_DOWN(bar_addr, aligned_mem_size);

	if (epf_bar[bar].phys_addr + bar_size < limit)
		return -ENOMEM;

	epf_bar[bar].addr = NULL;
	epf_bar[bar].size = bar_size;
	epf_bar[bar].mem_size = aligned_mem_size;
	epf_bar[bar].barno = bar;
	if (upper_32_bits(size) || epc_features->bar[bar].only_64bit)
		epf_bar[bar].flags |= PCI_BASE_ADDRESS_MEM_TYPE_64;
	else
		epf_bar[bar].flags |= PCI_BASE_ADDRESS_MEM_TYPE_32;

	return 0;
}
EXPORT_SYMBOL_GPL(pci_epf_assign_bar_space);

static void pci_epf_remove_cfs(struct pci_epf_driver *driver)
{
	struct config_group *group, *tmp;

	if (!IS_ENABLED(CONFIG_PCI_ENDPOINT_CONFIGFS))
		return;

	mutex_lock(&pci_epf_mutex);
	list_for_each_entry_safe(group, tmp, &driver->epf_group, group_entry)
		pci_ep_cfs_remove_epf_group(group);
	WARN_ON(!list_empty(&driver->epf_group));
	mutex_unlock(&pci_epf_mutex);
}

/**
 * pci_epf_unregister_driver() - unregister the PCI EPF driver
 * @driver: the PCI EPF driver that has to be unregistered
 *
 * Invoke to unregister the PCI EPF driver.
 */
void pci_epf_unregister_driver(struct pci_epf_driver *driver)
{
	pci_epf_remove_cfs(driver);
	driver_unregister(&driver->driver);
}
EXPORT_SYMBOL_GPL(pci_epf_unregister_driver);

static int pci_epf_add_cfs(struct pci_epf_driver *driver)
{
	struct config_group *group;
	const struct pci_epf_device_id *id;

	if (!IS_ENABLED(CONFIG_PCI_ENDPOINT_CONFIGFS))
		return 0;

	INIT_LIST_HEAD(&driver->epf_group);

	id = driver->id_table;
	while (id->name[0]) {
		group = pci_ep_cfs_add_epf_group(id->name);
		if (IS_ERR(group)) {
			pci_epf_remove_cfs(driver);
			return PTR_ERR(group);
		}

		mutex_lock(&pci_epf_mutex);
		list_add_tail(&group->group_entry, &driver->epf_group);
		mutex_unlock(&pci_epf_mutex);
		id++;
	}

	return 0;
}

/**
 * __pci_epf_register_driver() - register a new PCI EPF driver
 * @driver: structure representing PCI EPF driver
 * @owner: the owner of the module that registers the PCI EPF driver
 *
 * Invoke to register a new PCI EPF driver.
 */
int __pci_epf_register_driver(struct pci_epf_driver *driver,
			      struct module *owner)
{
	int ret;

	if (!driver->ops)
		return -EINVAL;

	if (!driver->ops->bind || !driver->ops->unbind)
		return -EINVAL;

	driver->driver.bus = &pci_epf_bus_type;
	driver->driver.owner = owner;

	ret = driver_register(&driver->driver);
	if (ret)
		return ret;

	pci_epf_add_cfs(driver);

	return 0;
}
EXPORT_SYMBOL_GPL(__pci_epf_register_driver);

/**
 * pci_epf_destroy() - destroy the created PCI EPF device
 * @epf: the PCI EPF device that has to be destroyed.
 *
 * Invoke to destroy the PCI EPF device created by invoking pci_epf_create().
 */
void pci_epf_destroy(struct pci_epf *epf)
{
	device_unregister(&epf->dev);
}
EXPORT_SYMBOL_GPL(pci_epf_destroy);

/**
 * pci_epf_create() - create a new PCI EPF device
 * @name: the name of the PCI EPF device. This name will be used to bind the
 *	  EPF device to a EPF driver
 *
 * Invoke to create a new PCI EPF device by providing the name of the function
 * device.
 */
struct pci_epf *pci_epf_create(const char *name)
{
	int ret;
	struct pci_epf *epf;
	struct device *dev;
	int len;

	epf = kzalloc_obj(*epf);
	if (!epf)
		return ERR_PTR(-ENOMEM);

	len = strchrnul(name, '.') - name;
	epf->name = kstrndup(name, len, GFP_KERNEL);
	if (!epf->name) {
		kfree(epf);
		return ERR_PTR(-ENOMEM);
	}

	/* VFs are numbered starting with 1. So set BIT(0) by default */
	epf->vfunction_num_map = 1;
	INIT_LIST_HEAD(&epf->pci_vepf);
	INIT_LIST_HEAD(&epf->db_groups);

	dev = &epf->dev;
	device_initialize(dev);
	dev->bus = &pci_epf_bus_type;
	dev->type = &pci_epf_type;
	mutex_init(&epf->lock);

	ret = dev_set_name(dev, "%s", name);
	if (ret) {
		put_device(dev);
		return ERR_PTR(ret);
	}

	ret = device_add(dev);
	if (ret) {
		put_device(dev);
		return ERR_PTR(ret);
	}

	return epf;
}
EXPORT_SYMBOL_GPL(pci_epf_create);

/**
 * pci_epf_align_inbound_addr() - Align the given address based on the BAR
 *				  alignment requirement
 * @epf: the EPF device
 * @addr: inbound address to be aligned
 * @bar: the BAR number corresponding to the given addr
 * @base: base address matching the @bar alignment requirement
 * @off: offset to be added to the @base address
 *
 * Helper function to align input @addr based on BAR's alignment requirement.
 * The aligned base address and offset are returned via @base and @off.
 *
 * NOTE: The pci_epf_alloc_space() function already accounts for alignment.
 * This API is primarily intended for use with other memory regions not
 * allocated by pci_epf_alloc_space(), such as peripheral register spaces or
 * the message address of a platform MSI controller.
 *
 * Return: 0 on success, errno otherwise.
 */
int pci_epf_align_inbound_addr(struct pci_epf *epf, enum pci_barno bar,
			       u64 addr, dma_addr_t *base, size_t *off)
{
	/*
	 * Most EP controllers require the BAR start address to be aligned to
	 * the BAR size, because they mask off the lower bits.
	 *
	 * Alignment to BAR size also works for controllers that support
	 * unaligned addresses.
	 */
	u64 align = epf->bar[bar].size;

	*base = round_down(addr, align);
	*off = addr & (align - 1);

	return 0;
}
EXPORT_SYMBOL_GPL(pci_epf_align_inbound_addr);

/*
 * Doorbell mode, tracked internally per EPF device.  Not exposed to EPF
 * function drivers — they interact exclusively through pci_epf_map_doorbells(),
 * pci_epf_request_doorbell(), and the public fields of pci_epf_doorbell
 * (offset, data).
 */
enum pci_epf_db_mode {
	PCI_EPF_DB_MODE_POLL,
	PCI_EPF_DB_MODE_VARIABLE,
	PCI_EPF_DB_MODE_FIXED,
};

/*
 * Per-doorbell context for the threaded IRQ wrapper.  Allocated as a contiguous
 * array alongside the db[] array and freed in pci_epf_unmap_doorbells().
 */
struct pci_epf_db_irq_ctx {
	struct pci_epf_db_group *grp;
	int index;
};

/* ---- internal helpers ---- */

/**
 * pci_epf_alloc_hw_doorbells() - Allocate MSI-backed doorbells from the EPC
 *
 * Internal helper.  Calls the EPC's alloc_doorbells op with temporary primitive
 * arrays and folds the results into grp->db[].  Computes Variable Mode offsets
 * (addr_i - min_addr) and data values from the MSI messages.
 */
static int pci_epf_alloc_hw_doorbells(struct pci_epf_db_group *grp,
				      u16 num_db)
{
	struct pci_epf *epf = grp->epf;
	struct pci_epf_doorbell *db;
	struct msi_msg *tmp_msgs;
	int *tmp_virqs;
	u64 min_addr, addr;
	int ret, i;

	if (!epf->epc->ops->alloc_doorbells)
		return -EOPNOTSUPP;

	db = kcalloc(num_db, sizeof(*db), GFP_KERNEL);
	if (!db)
		return -ENOMEM;

	tmp_msgs = kcalloc(num_db, sizeof(*tmp_msgs), GFP_KERNEL);
	if (!tmp_msgs) {
		ret = -ENOMEM;
		goto err_free_db;
	}

	tmp_virqs = kcalloc(num_db, sizeof(*tmp_virqs), GFP_KERNEL);
	if (!tmp_virqs) {
		ret = -ENOMEM;
		goto err_free_msgs;
	}

	ret = epf->epc->ops->alloc_doorbells(epf->epc, epf->func_no,
					      epf->vfunc_no, num_db,
					      tmp_msgs, tmp_virqs);
	if (ret)
		goto err_free_virqs;

	for (i = 0; i < num_db; i++) {
		db[i].msg  = tmp_msgs[i];
		db[i].virq = tmp_virqs[i];
	}

	/*
	 * Compute Variable Mode offsets: offset[i] = addr_i - min(addr).
	 * The entry at the lowest physical MSI address lands at offset 0.
	 */
	min_addr = ((u64)db[0].msg.address_hi << 32) | db[0].msg.address_lo;
	for (i = 1; i < num_db; i++) {
		addr = ((u64)db[i].msg.address_hi << 32) | db[i].msg.address_lo;
		if (addr < min_addr)
			min_addr = addr;
	}
	for (i = 0; i < num_db; i++) {
		addr = ((u64)db[i].msg.address_hi << 32) | db[i].msg.address_lo;
		db[i].offset = addr - min_addr;
		db[i].data   = db[i].msg.data;
	}

	grp->db     = db;
	grp->num_db = num_db;

err_free_virqs:
	kfree(tmp_virqs);
err_free_msgs:
	kfree(tmp_msgs);
err_free_db:
	if (ret)
		kfree(db);
	return ret;
}

/**
 * pci_epf_alloc_poll_doorbells() - Allocate software poll-mode doorbells
 *
 * Internal helper.  Creates doorbell descriptors with no hardware backing.
 * Offsets are set to base + i * stride; data values are i + 1 (non-zero
 * sentinel convention).
 */
static int pci_epf_alloc_poll_doorbells(struct pci_epf_db_group *grp,
					u16 num_db, u64 base, u32 stride)
{
	struct pci_epf_doorbell *db;
	int i;

	db = kcalloc(num_db, sizeof(*db), GFP_KERNEL);
	if (!db)
		return -ENOMEM;

	for (i = 0; i < num_db; i++) {
		db[i].offset = base + (u64)i * stride;
		db[i].data   = i + 1;
		/* virq = 0, msg = zeroed, cb/poll_addr = NULL from kcalloc */
	}

	grp->db     = db;
	grp->num_db = num_db;
	return 0;
}

static void pci_epf_free_hw_doorbells(struct pci_epf_db_group *grp)
{
	struct pci_epf *epf = grp->epf;

	if (epf->epc->ops->free_doorbells)
		epf->epc->ops->free_doorbells(epf->epc, epf->func_no,
					      epf->vfunc_no);
}

/* ---- poll worker ---- */

#define PCI_EPF_DB_POLL_INTERVAL_MS	5
#define PCI_EPF_DB_POLL_IDLE_MS		5

static bool pci_epf_db_poll_once(struct pci_epf_db_group *grp)
{
	struct pci_epf_doorbell *db;
	bool any_changed = false;
	u64 val;
	int i;

	for (i = 0; i < grp->num_db; i++) {
		db = &grp->db[i];
		if (!db->cb || !db->poll_addr)
			continue;

		if (grp->stride <= sizeof(u32))
			val = readl(db->poll_addr);
		else
			val = readq(db->poll_addr);

		if (val != db->poll_last_val) {
			db->poll_last_val = val;
			db->cb(grp->epf, i, db->cb_data);
			any_changed = true;
		}
	}

	return any_changed;
}

static void pci_epf_db_poll_work_fn(struct work_struct *work)
{
	struct pci_epf_db_group *grp = container_of(work,
						    struct pci_epf_db_group,
						    poll_work.work);
	unsigned long limit, last;

	if (!(grp->flags & PCI_EPF_DB_POLL_FAST)) {
		/* Relaxed mode: single pass, reschedule */
		pci_epf_db_poll_once(grp);
		if (grp->poll_active)
			schedule_delayed_work(&grp->poll_work,
					      msecs_to_jiffies(PCI_EPF_DB_POLL_INTERVAL_MS));
		return;
	}

	/* Fast mode: busy-loop while active, back off when idle */
	limit = jiffies;
	last = jiffies;

	while (grp->poll_active) {
		if (pci_epf_db_poll_once(grp)) {
			last = jiffies;
			continue;
		}

		/*
		 * Avoid RCU stalls by yielding after running continuously
		 * for too long.
		 */
		if (time_is_before_jiffies(limit + secs_to_jiffies(1))) {
			cond_resched();
			limit = jiffies;
			continue;
		}

		/* Back off to delayed_work after idle threshold */
		if (time_is_before_jiffies(last +
					   msecs_to_jiffies(PCI_EPF_DB_POLL_IDLE_MS)))
			break;

		cpu_relax();
	}

	if (grp->poll_active)
		schedule_delayed_work(&grp->poll_work,
				      msecs_to_jiffies(PCI_EPF_DB_POLL_INTERVAL_MS));
}

/* ---- threaded IRQ wrapper for MSI mode ---- */

static irqreturn_t pci_epf_db_irq_thread(int irq, void *dev_id)
{
	struct pci_epf_db_irq_ctx *ctx = dev_id;
	struct pci_epf_doorbell *db = &ctx->grp->db[ctx->index];

	if (db->cb)
		db->cb(ctx->grp->epf, ctx->index, db->cb_data);

	return IRQ_HANDLED;
}

/* ---- mode selection ---- */

static int pci_epf_select_db_mode(unsigned int caps, unsigned long flags,
				  bool fixed_layout,
				  enum pci_epf_db_mode *mode)
{
	/*
	 * Variable layout (stride == 0): offsets come from MSI topology, so
	 * hardware MSI is mandatory.  Poll mode cannot determine variable
	 * offsets.
	 */
	if (!fixed_layout) {
		if (flags & PCI_EPF_DB_FORCE_POLL)
			return -EINVAL;
		if (!(caps & PCI_EPC_DB_CAP_VARIABLE))
			return -ENOTSUPP;
		*mode = PCI_EPF_DB_MODE_VARIABLE;
		return 0;
	}

	/* Fixed layout (stride > 0): prefer HW, fall back to poll */
	if (!(flags & PCI_EPF_DB_FORCE_POLL) &&
	    (caps & PCI_EPC_DB_CAP_FIXED)) {
		*mode = PCI_EPF_DB_MODE_FIXED;
		return 0;
	}

	if (flags & PCI_EPF_DB_FORCE_HW)
		return -ENOTSUPP;

	*mode = PCI_EPF_DB_MODE_POLL;
	return 0;
}

/* ---- public API ---- */

/**
 * pci_epf_map_doorbells() - Allocate doorbells and map them to a BAR
 * @epf: the EPF device
 * @num_db: number of doorbells to create
 * @barno: BAR to assign for doorbell access by the RC
 * @base: byte offset within @barno for the first doorbell slot
 * @stride: byte distance between consecutive doorbell slots.  When non-zero,
 *     a **fixed layout** is used: offsets are base + i * stride.  When zero,
 *     a **variable layout** is used: offsets are determined by the MSI address
 *     topology and @base is ignored.
 * @flags: bitmask of PCI_EPF_DB_* flags controlling mechanism selection:
 *     - 0: prefer hardware MSI, fall back to software poll
 *     - PCI_EPF_DB_FORCE_HW: require hardware MSI, fail if unavailable
 *     - PCI_EPF_DB_FORCE_POLL: force software poll, skip hardware
 *     - PCI_EPF_DB_POLL_FAST: use adaptive busy-loop poll strategy
 *
 * If epf->bar[@barno] is already allocated (addr != NULL), the BAR is treated
 * as pre-allocated and will not be reallocated or freed by the doorbell layer.
 *
 * Multiple doorbell groups may be mapped per EPF device.  Each group is
 * independent and tracks its own BAR region, poll worker, and callbacks.
 *
 * After a successful return, grp->db[i].offset and grp->db[i].data are
 * populated for all modes, and epf->bar[@barno] is configured.  Doorbell
 * events are delivered via callbacks registered with pci_epf_request_doorbell().
 *
 * Return: pointer to doorbell group on success, ERR_PTR on failure.
 */
struct pci_epf_db_group *pci_epf_map_doorbells(struct pci_epf *epf, u16 num_db,
				  enum pci_barno barno, u64 base, u32 stride,
				  unsigned long flags)
{
	const struct pci_epc_features *epc_features;
	struct pci_epf_db_group *grp;
	enum pci_epf_db_mode mode;
	bool bar_preallocated;
	unsigned int caps;
	void *bar_vaddr;
	int ret, i;

	if (!num_db)
		return ERR_PTR(-EINVAL);

	epc_features = pci_epc_get_features(epf->epc, epf->func_no,
					    epf->vfunc_no);
	caps = epc_features ? epc_features->doorbell_caps : 0;
	caps |= PCI_EPC_DB_CAP_POLL; /* poll is always available */

	ret = pci_epf_select_db_mode(caps, flags, stride > 0, &mode);
	if (ret)
		return ERR_PTR(ret);

	grp = kzalloc(sizeof(*grp), GFP_KERNEL);
	if (!grp)
		return ERR_PTR(-ENOMEM);

	grp->epf = epf;
	grp->barno = barno;
	grp->flags = flags;
	grp->stride = stride;
	INIT_LIST_HEAD(&grp->list);

	bar_preallocated = epf->bar[barno].addr != NULL;

	/*
	 * For MSI-backed modes, try hardware allocation first.  If it fails
	 * (e.g. platform MSI not available at runtime), fall back to poll
	 * unless the caller insists on hardware.
	 */
	if (mode == PCI_EPF_DB_MODE_FIXED || mode == PCI_EPF_DB_MODE_VARIABLE) {
		ret = pci_epf_alloc_hw_doorbells(grp, num_db);
		if (ret) {
			if (flags & PCI_EPF_DB_FORCE_HW)
				goto err_free_grp;
			if (mode == PCI_EPF_DB_MODE_VARIABLE)
				goto err_free_grp; /* variable needs MSI */
			dev_dbg(&epf->dev,
				"HW doorbell alloc failed (%d), falling back to poll\n",
				ret);
			mode = PCI_EPF_DB_MODE_POLL;
		}
	}

	switch (mode) {
	case PCI_EPF_DB_MODE_FIXED: {
		struct msi_msg *tmp_msgs;
		u64 *tmp_offsets;
		size_t bar_size;

		/*
		 * Program iATU: translate writes at base + i * stride into the
		 * MSI transactions for each doorbell.
		 */
		tmp_offsets = kcalloc(num_db, sizeof(*tmp_offsets), GFP_KERNEL);
		if (!tmp_offsets) {
			ret = -ENOMEM;
			goto err_free_hw;
		}

		tmp_msgs = kcalloc(num_db, sizeof(*tmp_msgs), GFP_KERNEL);
		if (!tmp_msgs) {
			kfree(tmp_offsets);
			ret = -ENOMEM;
			goto err_free_hw;
		}

		for (i = 0; i < num_db; i++) {
			tmp_offsets[i] = base + (u64)i * stride;
			tmp_msgs[i]    = grp->db[i].msg;
		}

		ret = epf->epc->ops->map_doorbells(epf->epc, epf->func_no,
						   epf->vfunc_no, barno,
						   num_db, tmp_offsets,
						   tmp_msgs);
		kfree(tmp_msgs);
		kfree(tmp_offsets);
		if (ret)
			goto err_free_hw;

		if (!bar_preallocated) {
			bar_size = base + (u64)num_db * stride;
			bar_vaddr = pci_epf_alloc_space(epf, bar_size, barno,
							epc_features,
							PRIMARY_INTERFACE);
			if (!bar_vaddr) {
				ret = -ENOMEM;
				goto err_free_hw;
			}

			ret = pci_epc_set_bar(epf->epc, epf->func_no,
					      epf->vfunc_no, &epf->bar[barno]);
			if (ret)
				goto err_free_bar;
		}

		/* Update offsets to the fixed positions */
		for (i = 0; i < num_db; i++)
			grp->db[i].offset = base + (u64)i * stride;
		break;
	}

	case PCI_EPF_DB_MODE_VARIABLE: {
		u64 min_addr, max_addr, addr;
		dma_addr_t bar_base;
		size_t bar_off;
		size_t bar_size;

		/*
		 * Compute the MSI address bounding window.  The BAR must be
		 * assigned to this physical range so that RC writes hit the
		 * MSI target addresses directly.
		 */
		min_addr = U64_MAX;
		max_addr = 0;
		for (i = 0; i < num_db; i++) {
			addr = ((u64)grp->db[i].msg.address_hi << 32) |
			       grp->db[i].msg.address_lo;
			if (addr < min_addr)
				min_addr = addr;
			if (addr > max_addr)
				max_addr = addr;
		}
		bar_size = max_addr - min_addr + sizeof(u32);

		/*
		 * Align the base address for iATU requirements.  The alignment
		 * offset is added to each doorbell offset so they remain
		 * BAR-relative.
		 */
		ret = pci_epf_align_inbound_addr(epf, barno, min_addr,
						 &bar_base, &bar_off);
		if (ret)
			goto err_free_hw;

		ret = pci_epf_assign_bar_space(epf, bar_size + bar_off, barno,
					       epc_features, PRIMARY_INTERFACE,
					       bar_base);
		if (ret)
			goto err_free_hw;

		ret = pci_epc_set_bar(epf->epc, epf->func_no, epf->vfunc_no,
				      &epf->bar[barno]);
		if (ret)
			goto err_free_hw;

		/* Adjust offsets to include iATU alignment padding */
		for (i = 0; i < num_db; i++)
			grp->db[i].offset += bar_off;
		break;
	}

	case PCI_EPF_DB_MODE_POLL: {
		size_t bar_size;

		ret = pci_epf_alloc_poll_doorbells(grp, num_db, base, stride);
		if (ret)
			goto err_free_grp;

		if (!bar_preallocated) {
			bar_size = base + (u64)num_db * stride;
			bar_vaddr = pci_epf_alloc_space(epf, bar_size, barno,
							epc_features,
							PRIMARY_INTERFACE);
			if (!bar_vaddr) {
				ret = -ENOMEM;
				goto err_free_db;
			}
			memset(bar_vaddr, 0, bar_size);

			ret = pci_epc_set_bar(epf->epc, epf->func_no,
					      epf->vfunc_no, &epf->bar[barno]);
			if (ret)
				goto err_free_bar;
		}

		/* Set up poll addresses into the BAR memory */
		for (i = 0; i < num_db; i++)
			grp->db[i].poll_addr = epf->bar[barno].addr +
					       grp->db[i].offset;

		INIT_DELAYED_WORK(&grp->poll_work, pci_epf_db_poll_work_fn);
		break;
	}
	}

	grp->bar_owned = !bar_preallocated;
	list_add_tail(&grp->list, &epf->db_groups);
	return grp;

err_free_bar:
	if (!bar_preallocated)
		pci_epf_free_space(epf, epf->bar[barno].addr, barno,
				   PRIMARY_INTERFACE);
err_free_hw:
	if (mode != PCI_EPF_DB_MODE_POLL)
		pci_epf_free_hw_doorbells(grp);
err_free_db:
	kfree(grp->db);
	grp->db = NULL;
	grp->num_db = 0;
err_free_grp:
	kfree(grp);
	return ERR_PTR(ret);
}
EXPORT_SYMBOL_GPL(pci_epf_map_doorbells);

/**
 * pci_epf_unmap_doorbells() - Tear down doorbells and release all resources
 * @grp: the doorbell group to unmap (returned by pci_epf_map_doorbells())
 *
 * Reverse of pci_epf_map_doorbells().  Stops the poll worker (if active),
 * frees any registered IRQ handlers, clears the doorbell BAR, frees BAR
 * memory, releases MSI resources (if hardware-backed), and frees the doorbell
 * descriptor array.
 *
 * Safe to call with NULL (no-op).
 */
void pci_epf_unmap_doorbells(struct pci_epf_db_group *grp)
{
	struct pci_epf *epf;
	int i;

	if (!grp)
		return;

	epf = grp->epf;

	/* Stop poll worker first */
	if (grp->poll_active) {
		grp->poll_active = false;
		cancel_delayed_work_sync(&grp->poll_work);
	}

	/* Free any registered callbacks/IRQs */
	for (i = 0; i < grp->num_db; i++)
		pci_epf_free_doorbell(grp, i);

	/* Clear and free the BAR only if we allocated it */
	if (grp->bar_owned) {
		pci_epc_clear_bar(epf->epc, epf->func_no, epf->vfunc_no,
				  &epf->bar[grp->barno]);
		if (epf->bar[grp->barno].addr)
			pci_epf_free_space(epf, epf->bar[grp->barno].addr,
					   grp->barno, PRIMARY_INTERFACE);
	}

	/* Release MSI resources if hardware-backed */
	if (grp->db && grp->db[0].virq)
		pci_epf_free_hw_doorbells(grp);

	list_del(&grp->list);
	kfree(grp->db);
	kfree(grp);
}
EXPORT_SYMBOL_GPL(pci_epf_unmap_doorbells);

/**
 * pci_epf_request_doorbell() - Register a callback for a doorbell event
 * @grp: the doorbell group (returned by pci_epf_map_doorbells())
 * @index: doorbell index (0-based) within this group
 * @cb: callback function, invoked in process context
 * @data: opaque data passed to @cb
 *
 * For MSI-backed doorbells, registers a threaded IRQ handler that invokes @cb
 * when the RC triggers doorbell @index.  For poll-mode doorbells, stores the
 * callback and starts the poll worker when the first callback is registered.
 *
 * Callbacks always execute in process context and may sleep.
 *
 * Return: 0 on success, negative errno on failure.
 */
int pci_epf_request_doorbell(struct pci_epf_db_group *grp, int index,
			     pci_epf_doorbell_fn_t cb, void *data)
{
	struct pci_epf_doorbell *db;
	struct pci_epf_db_irq_ctx *ctx;
	int ret;

	if (!grp->db || index < 0 || index >= grp->num_db)
		return -EINVAL;

	db = &grp->db[index];
	db->cb = cb;
	db->cb_data = data;

	if (db->virq) {
		/* MSI mode: register threaded IRQ */
		ctx = kzalloc(sizeof(*ctx), GFP_KERNEL);
		if (!ctx)
			return -ENOMEM;

		ctx->grp = grp;
		ctx->index = index;

		ret = request_threaded_irq(db->virq, NULL,
					   pci_epf_db_irq_thread,
					   IRQF_ONESHOT,
					   "pci-epf-doorbell", ctx);
		if (ret) {
			kfree(ctx);
			db->cb = NULL;
			db->cb_data = NULL;
			return ret;
		}
		/*
		 * Stash the ctx pointer so we can retrieve it in
		 * pci_epf_free_doorbell().  Reuse poll_addr (NULL for MSI)
		 * as the storage — it's a union-like usage.
		 */
		db->poll_addr = (void __iomem *)ctx;
	} else if (db->poll_addr) {
		/*
		 * Poll mode: start the worker on first callback registration.
		 */
		if (!grp->poll_active) {
			grp->poll_active = true;
			schedule_delayed_work(&grp->poll_work,
					      msecs_to_jiffies(PCI_EPF_DB_POLL_INTERVAL_MS));
		}
	}

	return 0;
}
EXPORT_SYMBOL_GPL(pci_epf_request_doorbell);

/**
 * pci_epf_free_doorbell() - Unregister a doorbell callback
 * @grp: the doorbell group (returned by pci_epf_map_doorbells())
 * @index: doorbell index (0-based) within this group
 *
 * Frees the IRQ handler (MSI mode) or clears the callback (poll mode).
 * For poll mode, stops the poll worker when the last callback is unregistered.
 */
void pci_epf_free_doorbell(struct pci_epf_db_group *grp, int index)
{
	struct pci_epf_doorbell *db;
	bool any_active;
	int i;

	if (!grp->db || index < 0 || index >= grp->num_db)
		return;

	db = &grp->db[index];
	if (!db->cb)
		return;

	if (db->virq) {
		/* MSI mode: the ctx was stashed in poll_addr */
		struct pci_epf_db_irq_ctx *ctx =
			(struct pci_epf_db_irq_ctx *)db->poll_addr;

		free_irq(db->virq, ctx);
		kfree(ctx);
		db->poll_addr = NULL;
	}

	db->cb = NULL;
	db->cb_data = NULL;

	/* Poll mode: stop worker if no callbacks remain */
	if (grp->poll_active && !db->virq) {
		any_active = false;
		for (i = 0; i < grp->num_db; i++) {
			if (grp->db[i].cb) {
				any_active = true;
				break;
			}
		}
		if (!any_active) {
			grp->poll_active = false;
			cancel_delayed_work_sync(&grp->poll_work);
		}
	}
}
EXPORT_SYMBOL_GPL(pci_epf_free_doorbell);

static void pci_epf_dev_release(struct device *dev)
{
	struct pci_epf *epf = to_pci_epf(dev);

	kfree(epf->name);
	kfree(epf);
}

static const struct device_type pci_epf_type = {
	.release	= pci_epf_dev_release,
};

static const struct pci_epf_device_id *
pci_epf_match_id(const struct pci_epf_device_id *id, const struct pci_epf *epf)
{
	while (id->name[0]) {
		if (strcmp(epf->name, id->name) == 0)
			return id;
		id++;
	}

	return NULL;
}

static int pci_epf_device_match(struct device *dev, const struct device_driver *drv)
{
	struct pci_epf *epf = to_pci_epf(dev);
	const struct pci_epf_driver *driver = to_pci_epf_driver(drv);

	if (driver->id_table)
		return !!pci_epf_match_id(driver->id_table, epf);

	return !strcmp(epf->name, drv->name);
}

static int pci_epf_device_probe(struct device *dev)
{
	struct pci_epf *epf = to_pci_epf(dev);
	struct pci_epf_driver *driver = to_pci_epf_driver(dev->driver);

	if (!driver->probe)
		return -ENODEV;

	epf->driver = driver;

	return driver->probe(epf, pci_epf_match_id(driver->id_table, epf));
}

static void pci_epf_device_remove(struct device *dev)
{
	struct pci_epf *epf = to_pci_epf(dev);
	struct pci_epf_driver *driver = to_pci_epf_driver(dev->driver);

	if (driver->remove)
		driver->remove(epf);
	epf->driver = NULL;
}

static const struct bus_type pci_epf_bus_type = {
	.name		= "pci-epf",
	.match		= pci_epf_device_match,
	.probe		= pci_epf_device_probe,
	.remove		= pci_epf_device_remove,
};

static int __init pci_epf_init(void)
{
	int ret;

	ret = bus_register(&pci_epf_bus_type);
	if (ret) {
		pr_err("failed to register pci epf bus --> %d\n", ret);
		return ret;
	}

	return 0;
}
module_init(pci_epf_init);

static void __exit pci_epf_exit(void)
{
	bus_unregister(&pci_epf_bus_type);
}
module_exit(pci_epf_exit);

MODULE_DESCRIPTION("PCI EPF Library");
MODULE_AUTHOR("Kishon Vijay Abraham I <kishon@ti.com>");
