# Permission preview for a fictional workspace

Ada can read East and annotate West. Can she annotate East? Would she be able to read a fourth folder in East? This [MAP-061](https://github.com/stamp-red/MAPP/issues/61) specification shows how a reviewer can answer both questions before choosing a rule. The examples describe a future team workspace. They grant no access and have no effect on a [bundle](bundle-v1.md) already delivered to a recipient.

## PERM-01 and two memberships

Ada belongs to East readers and West reviewers. These are the only resource rules in the starting policy.

| Rule | Group | Action | Scope |
| --- | --- | --- | --- |
| E | East readers | Read | Project East itself |
| W | West reviewers | Annotate | Project West itself |

For each member, action and resource, look for a rule in a group the member belongs to. That same rule must cover both the requested action and the target. Read and annotate are independent actions here. A project grant covers only the project unless a rule explicitly includes children.

Every **Yes** must cite the matching rule so the reviewer can trace the grant to its group, action and scope. **No** means no rule matches all three conditions. With no folder rules yet, Ada can neither read nor annotate any folder.

| Ada's target | Read | Annotate |
| --- | --- | --- |
| East | Yes · E | No |
| West | No | Yes · W |

E covers East but allows only reading. W allows annotation only on West. Combining the action from W with the project from E would give Ada a grant neither group supplies. The same mistake in reverse would let her read West.

## PERM-02 and a fourth folder

East and West are the only parents that can accept new folders. The workspace root is fixed and folders are leaves. East has three folders of approved examples. West has none. Preview one hypothetical child named April under each project, keeping the parent identity in the target.

Keep E and W. Compare two alternatives for East readers. **Named** adds N1, N2 and N3 together. **Inherited** adds H alone. Both proposals leave annotation unchanged.

| Rule | Group | Action | Scope |
| --- | --- | --- | --- |
| N1 | East readers | Read | East / January only |
| N2 | East readers | Read | East / February only |
| N3 | East readers | Read | East / March only |
| H | East readers | Read | Every direct folder of East, including future children |

| Ada's target | When | Read · Named | Read · Inherited | Annotate · Both |
| --- | --- | --- | --- | --- |
| East | Current | Yes · E | Yes · E | No |
| West | Current | No | No | Yes · W |
| East / January | Current | Yes · N1 | Yes · H | No |
| East / February | Current | Yes · N2 | Yes · H | No |
| East / March | Current | Yes · N3 | Yes · H | No |
| East / April | Hypothetical | No | Yes · H | No |
| West / April | Hypothetical | No | No | No |

Both alternatives give Ada the same answers on all five current resources. **Only one future answer differs.** Reading East / April requires H because N1 through N3 identify existing folders individually. West / April stays outside H even though it has the same folder name. If a proposed change should cover only today's examples, keep the named grants.

## Workspace actions

Evaluate workspace actions separately, without a resource target. In this example Ada also belongs to Directory readers. Its sole workspace rule G lets members list workspace members. E, W, N1 through N3 and H cannot supply workspace actions. G cannot grant project or folder access.

| Ada's workspace action | Starting policy | Named | Inherited |
| --- | --- | --- | --- |
| List members | Yes · G | Yes · G | Yes · G |
| Invite a member | No | No | No |

Removing Ada from Directory readers would change only the list-members answer. All resource answers would stay the same.
