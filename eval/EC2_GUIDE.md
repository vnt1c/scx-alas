# Running the evaluation on AWS EC2

This guide takes you from no AWS account to results copied back to sched-vm. It assumes the
evaluation scripts already pass in short mode on sched-vm (step 7d). Quota names and console labels
below are from memory and may have changed. Prices are us-east-2 on-demand Linux rates from
third-party trackers; confirm them on the AWS page in section 2 before launching.

**Order and timeline.** Sign up (4.1), do the onboarding tasks (4.2), create the zero-spend budget (4.3),
upgrade to the Paid plan (4.4), and only then, once the account is fully active, request the vCPU
quota (4.5). A Free-plan account asking for bare metal looks inconsistent, and a brand-new account
is more likely to be approved for exactly what it needs (96 vCPUs). The deadline is **Dec 11**
(18 days from Nov 23). If 96 is not approved by **Nov 30** (day 7), use whatever was granted
(section 1: 64 -> `c7g.metal`, 32 -> `c7g.8xlarge`) instead of waiting.

## 1. Which instance

| | Recommended | Cheaper fallback | Last resort |
|---|---|---|---|
| Type | `c7i.metal-24xl` | `c7g.metal` | `c7g.8xlarge` |
| CPU | Intel Sapphire Rapids, x86 | AWS Graviton3, arm64 | Graviton3, arm64 |
| Size | 96 vCPUs (48 cores x 2 SMT), 192 GiB | 64 cores (no SMT), 128 GiB | 32 vCPUs, 64 GiB |
| Bare metal | yes | yes | no (virtualized) |
| On-demand rate, us-east-2 | $4.284/h | $2.32/h | $1.156/h |
| vCPU quota needed | 96 | 64 | 32 |

Why bare metal: a scheduler experiment measures wakeup latencies in the tens of microseconds. On a
virtualized instance the hypervisor adds its own scheduling, steal time and vCPU wake-up delay; on
sched-vm that floor alone is ~115 us p50 on an idle CPU. Bare metal removes that layer, and on AWS
the metal size usually costs the same as the largest virtualized size of the same family.

Why `c7i.metal-24xl`: x86 is what most published sched_ext and EEVDF results use; 96 vCPUs gives the
64+ CPU scale the proposal asks about (and the 8/32/96 CPU-count runs); SMT makes it a realistic
server. It is the first time our code runs on x86, which `ec2_setup.sh` checks before any long run.

Why `c7g.metal` as the fallback: about half the price, real hardware, and the same architecture as
sched-vm, where everything has been tested. Costs to the evaluation: no SMT, a single last-level
cache, and the top CPU-count point becomes 64 instead of 96.

The virtualized `c7g.8xlarge` is only worth it if bare metal quota is refused. Costs: hypervisor noise
in every latency number, the wake-from-halt floor seen on sched-vm, and no point above 32 CPUs, so the
global-DSQ scalability question cannot be answered.

All three work without code changes: the build picks the architecture from `uname -m`,
`ec2_setup.sh` regenerates `vmlinux.h` for whatever kernel it finds, and `run.sh` sizes everything
(hog counts, `make -j`, the CPU-count points) from the machine's own CPU count. Pick whichever the
approved quota allows: 96 or more vCPUs -> `c7i.metal-24xl`, 64 -> `c7g.metal`, 32 -> `c7g.8xlarge`.

## 2. Cost estimate

Billing is per second (minimum 60 s) while the instance is running; a stopped instance only pays
for its disk.

| Item | Hours |
|---|---|
| Setup (`ec2_setup.sh`: packages, kernel source, Rust build of scx_flash, checks) | ~1.5 |
| Short-mode pass of the whole matrix, plus checking it | ~0.5 |
| Full matrix, 5 repeats, incl. the CPU-count runs (`run.sh --plan --measured results/vmfull`: 8.94 h) | ~8.9 |
| Rerun margin (+50%) | ~4.5 |
| **Total** | **~15.4** |

| Instance | Rate | 15.4 h |
|---|---|---|
| `c7i.metal-24xl` | $4.284/h | **$65.97** |
| `c7g.metal` | $2.32/h | $35.73 |
| `c7g.8xlarge` | $1.156/h | $17.80 |

Disk: 100 GiB gp3 at $0.08/GB-month is $8.00 per month, about $0.011/h, billed while the volume
exists (running or stopped): ~$1.30 if it lives five days. Every option fits in ~$200; the
recommended one leaves ~$130 for a second full attempt. Per-run times come from a full-mode run on
sched-vm (`results/vmfull`; most workloads run for a fixed time, so they carry over). `kbuild` and
`mixed` (85 of the runs, ~3.9 h) are still a guess of 162 s per run until the warm-up build on the
instance is timed; `run.sh` prints the updated figure each time.

Before launching, confirm the rate on AWS itself:

1. Open <https://aws.amazon.com/ec2/pricing/on-demand/>.
2. Set **Region** to *US East (Ohio)*, **Operating system** to *Linux*.
3. Search for the instance type and check the **On-Demand hourly rate**.
4. Open <https://aws.amazon.com/ebs/pricing/>, same region, and check the **gp3 price per GB-month**.

`run.sh` takes the hourly rate as an argument and prints the expected cost before it starts.

## 3. On-demand or spot

Use **on-demand**. Spot instances are 50-70% cheaper but AWS can reclaim them with two minutes'
notice, and bare-metal spot capacity is often unavailable. A reclaimed spot instance is terminated
by default, which deletes its disk and any results not yet copied off. The budget fits on-demand, so
the savings are not worth losing a multi-hour run. (`run.sh` is resumable, but only while the disk
survives.)

## 4. Account setup, from zero

Do these in order. Nothing here costs money; billing starts only when an instance is launched (6.2).

### 4.1 Sign up
1. Go to <https://aws.amazon.com/> and choose **Create an AWS Account**.
2. Enter an email and account name. This creates the *root user*.
3. Add a payment card (required even with credits) and verify your phone number.
4. When asked for a plan, choose the **Free plan** for now; this is the one that grants the $100
   sign-up credit. You will upgrade in 4.4.
5. Sign in to the console, open your account menu (top right) → **Security credentials**, and turn
   on **MFA** for the root user.

### 4.2 Onboarding tasks for the extra credits
1. On the console home page, look for the panel listing the credit-earning tasks (around $20 each,
   up to $100). The exact list varies; typical tasks are launching an EC2 instance, creating a cost
   budget, and trying services such as Lambda, RDS or Bedrock.
2. Do each task with the smallest free option it offers, and **delete whatever it created** right
   after (instance, database, function), so nothing keeps billing.
3. The **cost budget** task doubles as the budget alert in 4.3.
4. Check the credits arrived: **Billing and Cost Management** → **Credits**. Note each credit's
   **expiration date** and **applicable products**, and confirm EC2 is included.

### 4.3 Budget alert
A $150 cost budget that excludes credits is not possible on a new account (the **Charge type**
filter has no values yet), so use a zero-spend budget instead.
1. **Billing and Cost Management** → **Budgets** → **Create budget** → **Use a template** →
   **Zero spend budget**.
2. Enter your email and create it. It emails you as soon as any spend is not covered by credits.
3. Credits are consumed silently, so also watch **Billing and Cost Management** → **Credits**
   (remaining balance) and **Bills** after each session.

### 4.4 Upgrade to the Paid plan
Bare-metal instances are not allowed on the Free plan.
1. **Billing and Cost Management** → look for **Upgrade plan** (or the plan banner at the top).
2. Upgrade to the **Paid plan**. Remaining credits carry over; recheck **Credits** afterwards.

### 4.5 vCPU quota increase
Request this last: the account should be fully active (verification finished, no pending-account
banner) and on the Paid plan first. New accounts usually cannot launch an instance this large, and a
request from a Free-plan or still-verifying account looks inconsistent and is more likely to be
refused or delayed.
1. Console search → **Service Quotas** → **AWS services** → **Amazon Elastic Compute Cloud (Amazon EC2)**.
2. Find **Running On-Demand Standard (A, C, D, H, I, M, R, T, Z) instances**. Its value is in vCPUs.
3. Make sure the region (top right) is **US East (Ohio)**: quotas are per region. Then choose
   **Request increase at account level**.
4. Request **96**: exactly what one `c7i.metal-24xl` needs. A smaller request is more likely to be
   approved on a brand-new account. If asked for a use case, paste:

   > I'm a university student running benchmarks for an operating systems course project: a custom
   > Linux CPU scheduler (sched_ext). I need a single c7i.metal-24xl in us-east-2 for about 20 hours
   > of total runtime over the next two weeks, on-demand, then it will be terminated. Bare metal is
   > required because the measurements are microsecond-level scheduling latencies that a hypervisor
   > would distort. Budget alerts are configured.

5. Wait for the email. If it is refused or lowered, reply on the support case and ask for **64**. If
   64 is granted, go with `c7g.metal` (section 1) without waiting further; 32 means `c7g.8xlarge`.
   No code changes are needed for either. If nothing usable is granted by **Nov 30**, use whatever
   was granted, and tell me.

## 5. Region, AMI and kernel

### 5.1 Region
Use **US East (Ohio), us-east-2**: the prices above are for it, and it has plenty of capacity.
**US East (N. Virginia), us-east-1** is the alternative, with the same prices; quotas would have to be
requested there too. If a launch fails with "insufficient capacity", try
another availability zone (5.3, step 6) before another region.

### 5.2 AMI
In the launch wizard (5.3), under **Application and OS Images**, choose **Ubuntu**, then
**Ubuntu Server 26.04 LTS (HVM), SSD Volume Type**, publisher Canonical, with architecture
**64-bit (x86)** for `c7i` or **64-bit (Arm)** for `c7g`. This matches sched-vm's distribution and
kernel series (7.0), where sched_ext is enabled.

### 5.3 Kernel with sched_ext
Ubuntu on EC2 runs the `-aws` kernel flavor, not `-generic`. Check it first thing after you log in,
before running anything else:

```
uname -r
grep CONFIG_SCHED_CLASS_EXT /boot/config-$(uname -r)
ls /sys/kernel/sched_ext
```

You want `CONFIG_SCHED_CLASS_EXT=y` and an existing directory. `ec2_setup.sh` refuses to continue
otherwise. If it is missing, switch to the generic kernel:

```
sudo apt-get update
sudo apt-get install -y linux-image-generic linux-tools-generic
dpkg -l 'linux-image-*-generic' | grep ^ii
sudo apt-get remove -y linux-aws linux-image-aws
sudo update-grub
sudo reboot
```

After the reboot, `uname -r` should end in `-generic`; rerun the three checks. If the instance does
not come back within ~10 minutes, terminate it and launch a fresh one; tell me and I'll find another
way.

## 6. Launching

### 6.1 Key pair and security group (free, do before launching)
1. EC2 console → **Key pairs** → **Create key pair**: name `alas-eval`, type **ED25519**, format
   **.pem**. The file downloads once; keep it.
2. Copy it to the machine you'll SSH from (sched-vm, if that is where the repo lives):
   `chmod 400 ~/alas-eval.pem`.
3. EC2 → **Security groups** → **Create security group**: name `alas-ssh`, one inbound rule
   **SSH, TCP 22, source My IP**. No other inbound rules.

### 6.2 Launch
1. EC2 → **Launch instance**. Name: `alas-eval`.
2. AMI: as in 5.2.
3. Instance type: `c7i.metal-24xl` (or the fallback).
4. Key pair: `alas-eval`.
5. Network settings → **Select existing security group** → `alas-ssh`.
6. Storage: **100 GiB gp3**, *Delete on termination* **yes**. (Kernel source and builds ~10 GB,
   PostgreSQL database and results a few more; 100 GiB leaves room.) To pick an availability zone,
   set the subnet in network settings.
7. **Advanced details** → **Shutdown behavior: Stop** (not Terminate), so `sudo shutdown -h now`
   stops billing for compute but keeps the disk and results.
8. **Launch instance**. Bare-metal instances take 5-15 minutes before SSH works.

### 6.3 Log in
```
ssh -i ~/alas-eval.pem ubuntu@<Public IPv4 DNS from the instance page>
```
The public address changes each time the instance is stopped and started.

## 7. Running

On the machine with the repo:
```
rsync -az --exclude build/ --exclude vmlinux.h --exclude results/ \
	-e "ssh -i ~/alas-eval.pem" ~/scx-alas/ ubuntu@<host>:~/scx-alas/
```

On the instance, inside tmux so a dropped connection does not kill anything:
```
tmux new -s eval
mkdir -p ~/scx-alas/results
~/scx-alas/eval/setup/ec2_setup.sh 2>&1 | tee ~/scx-alas/results/setup.log
```
Logs go under `results/` so the copy-back rsync picks them up.
Then the short-mode pass of the whole matrix (~15-30 min). Use `--id ec2short`: a plain `short`
would overwrite sched-vm's own `results/short` when copied back. Replace `4.284` with the confirmed
rate:
```
sudo ~/scx-alas/eval/run.sh --short --id ec2short --rate 4.284 2>&1 | tee ~/scx-alas/results/ec2short.log
python3 ~/scx-alas/eval/summarize.py ~/scx-alas/results/ec2short
```
Copy the results back (rsync below) and **stop the instance** while I check it. The summary
ends with proposed controller targets for `mixed` (two values inside the p99 range the fixed-B runs
achieved); once you confirm them, the controller configs are updated before the full run. After that, the
full run, with auto-shutdown so the instance stops by itself when it finishes or fails:
```
sudo ~/scx-alas/eval/run.sh --rate 4.284 --shutdown 2>&1 | tee -a ~/scx-alas/results/full.log
```
`run.sh` prints the run list, estimated hours and cost, then waits 10 s before starting (Ctrl-C to
abort). It checks every run's output as soon as the run finishes and stops on the first bad one,
naming the run and its log. It is resumable: rerunning the same command skips every run that
already finished, so after a crash, a failure you've fixed, or a stop, just run it again.
`run.sh --plan` prints the list and estimate without running anything.

The CPU-count runs (8, 32 and all CPUs, for the global-DSQ question) are part of the matrix; they
take CPUs offline in whole cores and bring them back after each run.

tmux: detach with `Ctrl-b` then `d`; reattach with `tmux attach -t eval`.

Copy results back into `results/ec2/` on sched-vm (run this after every session, not just at the
end):
```
rsync -az -e "ssh -i ~/alas-eval.pem" ubuntu@<host>:~/scx-alas/results/ ~/scx-alas/results/ec2/
```

## 8. Pre-launch checklist

Billed time starts at launch, so all of this happens first:

- [ ] Quota increase approved (4.5); instance type chosen to match it (section 1)
- [ ] Paid plan active, credits visible, and EC2 listed under applicable products (4.2, 4.4)
- [ ] Zero-spend budget created (4.3)
- [ ] Key pair downloaded and `chmod 400`; security group `alas-ssh` created (6.1)
- [ ] Hourly rate confirmed on the AWS pricing page (section 2) and passed to `run.sh`
- [ ] Step 7d passed on sched-vm, everything committed
- [ ] This guide open, with the rsync and tmux commands ready to paste

## 9. Stopping, terminating and teardown

- **Stop**: compute billing ends; the disk (and results) stays and costs ~$8/month for 100 GiB.
  Use this between sessions, e.g. while I check the short-mode output.
- **Terminate**: deletes the instance and its disk. Only after the results are copied off.

Teardown checklist, at the end:

- [ ] Results copied with rsync and opened locally (section 7)
- [ ] Instance terminated: EC2 → Instances → select → **Instance state** → **Terminate**
- [ ] EC2 → **Volumes**: no volume left in state *available*
- [ ] EC2 → **Snapshots**: none (we never create any; delete any that exist)
- [ ] EC2 → **Elastic IPs**: none (we never allocate any; release any that exist)
- [ ] Next day: **Billing and Cost Management** → **Bills** shows no ongoing EC2 charges
- [ ] Optional: delete the key pair and security group (they are free)
